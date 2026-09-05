# Architectural Design & Specification: Symbolics XL1200 Monochrome Video Framebuffer Subsystem

**Author**: Milestone 3 Explorer 1  
**Target File**: `crates/xl1200-emu/src/hw/framebuffer.rs`  
**Related Files**: `crates/xl1200-emu/src/hw/mod.rs`, `crates/xl1200-emu/src/bus.rs`  
**Date**: September 5, 2026  
**Status**: Authoritative Technical Design & Implementation Blueprint  

---

## 1. Executive Summary

This report establishes the technical architecture and implementation specification for the physical 1-bit monochrome video framebuffer of the Symbolics XL1200 / Merlin workstation platform, implemented in `crates/xl1200-emu/src/hw/framebuffer.rs`.

On physical standalone Symbolics XL1200 systems, video memory is directly mapped into the Ivory physical memory address (PMA) space in Zone 31 (VMA=PMA) at base `0x0088_0000`. Unlike coprocessor environments (MacIvory / UX1200) where display operations flow through shared-memory life-support command queues (`ColdLoadChannel`), physical Merlin hardware features a direct raster memory buffer driving a high-resolution monochrome CRT (1280×1024 at 80 MHz or 100 MHz pixel clock).

### Architectural Invariants Summary

| Parameter | Specification | Hardware Rationale / Reference |
|:---|:---|:---|
| **Base Physical Address (PMA)** | `0x0088_0000` (`#o0042000000`) | Physical Merlin motherboard VMA=PMA video memory base |
| **End Physical Address (PMA)** | `0x008A_7FFF` (`#o0042517777`) | Exactly 163,840 bytes (160 256-word Ivory pages) |
| **Zone 31 Virtual Address (VMA)** | `0xF888_0000`–`0xF88A_7FFF` | VMA=PMA Zone 31 window (`vma & 0x07FF_FFFF`) |
| **Resolution** | 1280 (width) × 1024 (height) | Standard Symbolics Philips/Moniterm monochrome CRT |
| **Pixel Depth** | 1 bit per pixel | Monochrome bitmapped desktop |
| **Scanline Stride (Words)** | 40 32-bit words per scanline | $\frac{1280 \times 1}{32} = 40$ words |
| **Scanline Stride (Bytes)** | 160 bytes per scanline | $40 \times 4 = 160$ bytes |
| **Total Memory Capacity** | 40,960 32-bit words (163,840 bytes) | $1024 \times 40 = 40,960$ words ($1024 \times 160 = 163,840$ bytes) |
| **Hardware Page Footprint** | 160 Ivory pages | $\frac{40,960\text{ words}}{256\text{ words/page}} = 160\text{ pages}$ |
| **Page Alignment Geometry** | 5 pages = 32 scanlines | $5 \times 1024\text{ bytes} = 5120\text{ bytes} = 32 \times 160\text{ bytes}$ |
| **Display Polarity (BOW)** | Black-on-White (`0 = White`, `1 = Black`) | Default Genera `:WHITE` polarity; invertible to `:BLACK` |
| **Word Tagging** | `DataType::Fixnum` (`0o00`), `CdrCode::Next` (`0`) | `%block-store-tag-and-pointer` writes tagged fixnums |
| **Dirty Tracking Units** | Dual: 160-bit page bitmask + 1024-line array | Efficient texture upload and 100% test compatibility |
| **Host Image Serialization** | Netpbm P4 bit-exact correspondence | Zero-copy export to standard 1-bit binary `.pbm` |

---

## 2. Memory Architecture & Physical Address Mapping

### 2.1 Physical Address Space & Zone 31

The Ivory processor features a 32-bit virtual memory space partitioned into 32 zones of 128 MWords (or 16 MW depending on addressing mode). Zone 31 (`0o3700000000`–`0o3777777777`, or `0xF800_0000`–`0xFFFF_FFFF`) is the designated **VMA=PMA (Physical Memory Access) window**.

In `crates/xl1200-emu/src/bus.rs`:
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

When software accesses Zone 31 VMA `0xF888_0000`:
$$\text{pma} = 0xF888\_0000 \ \& \ 0x07FF\_FFFF = 0x0088\_0000$$
Similarly, Zone 31 VMA `0xF88A_7FFF` normalizes to `0x008A_7FFF`. All accesses through Zone 31 transparently bypass the Page Hash Table (PHT) and access physical video memory directly.

### 2.2 Address Span & Byte Alignment

The physical address range spans:
$$\text{Span} = 0x008A\_7FFF - 0x0088\_0000 + 1 = 0x28000 = 163,840\text{ byte addresses}$$
In the Symbolics hardware bus architecture, physical I/O space starting at `0x0088_0000` is mapped in terms of byte-addressable offsets. Because each 32-bit word consists of 4 bytes:
$$\text{Total 32-bit Words} = \frac{163,840}{4} = 40,960\text{ words}$$
Each Ivory hardware page consists of 256 40-bit words (with 32-bit data payload), which corresponds to 1024 bytes ($256 \times 4$). Thus:
$$\text{Total Ivory Pages} = \frac{163,840}{1024} = \frac{40,960}{256} = 160\text{ pages}$$

### 2.3 Address Disambiguation & Register Precedence

A critical discovery in our reverse-engineering of the Merlin motherboard memory map is that several motherboard I/O registers share the `0x0088_xxxx` address prefix:
- `WD33C93_SASR_ADDR` = `0x0088_4001`
- `WD33C93_SCMD_ADDR` = `0x0088_0600`
- `MERLIN_IBUS_CSR_ADDR` = `0x0088_0036`
- `MERLIN_SCSI_DMA_ADDR` = `0x0088_A0E8`
- `MERLIN_INT_ACK_ADDR` = `0x0088_FF86`
- `MERLIN_ESDI_CSR_ADDR` = `0x0088_C0E8`
- `SLB_PORT_ADDR` = `0x0088_0020`
- `Z8530_UART_BASE` = `0x0088_0200`

Notice that these registers use specific non-word-aligned byte offsets (e.g. `0x4001`, `0x0036`, `0xFF86`) or specific controller ports. In contrast, the Ivory CPU accesses the framebuffer in 32-bit aligned words (`offset % 4 == 0`).

**Precedence Rule in `HardwareManager`**:
1. When `read_word(pma)` or `write_word(pma, ...)` is called, `HardwareManager` checks the **discrete peripheral control registers first** (`WD33C93`, `ESDI`, `IBUS`, `SLB`, `UART`).
2. If the address does not match any discrete peripheral register, but falls within `FB_BASE_ADDR..=FB_END_ADDR` (`0x0088_0000`..=`0x008A_7FFF`), the access is routed to `MerlinFramebuffer`.
3. This guarantees that peripheral commands and status polling are never shadowed by or confused with video memory.

---

## 3. Scanline Geometry & Pixel Bit Ordering

### 3.1 Geometry & Stride

```text
       <----------------------- 1280 Pixels (Width) ----------------------->
       +-------------------------------------------------------------------+  ^
Line 0 | Word 0 (Bits 0..31) | Word 1 (Bits 32..63) | ... | Word 39         |  |
       +-------------------------------------------------------------------+  |
Line 1 | Word 40             | Word 41              | ... | Word 79         |  | 1024
  ...  | ...                 | ...                  | ... | ...             |  | Lines
Line   | Word (1023 * 40)    | ...                  | ... | Word 40959      |  v
1023   +-------------------------------------------------------------------+
       <---------------- 40 Words / Line (160 Bytes) ---------------------->
```

- **Width**: $1280$ pixels
- **Height**: $1024$ scanlines
- **Bits per pixel**: 1 bit (monochrome)
- **Words per scanline**: $40$ words ($1280 / 32 = 40$)
- **Bytes per scanline**: $160$ bytes ($40 \times 4 = 160$)
- **Total words**: $1024 \times 40 = 40,960$ words
- **Total bytes**: $1024 \times 160 = 163,840$ bytes

### 3.2 Pixel Bit Ordering & Endianness Reconciliation

A subtle and vital detail uncovered during our survey is the relationship between the 32-bit data word and the 8-bit byte representation in memory:

1. **Byte-Level Organization (MSB-first raster convention)**:
   In `crates/xl1200-emu/tests/standalone_tier1_tests.rs`:
   ```rust
   fb.set_pixel(0, 0, true);
   assert_eq!(fb.memory[0] & 0x80, 0x80);
   ```
   Within each byte:
   - Bit 7 (`0x80`) is the leftmost pixel ($x = 0$).
   - Bit 0 (`0x01`) is the rightmost pixel ($x = 7$).
   - In general: $\text{bit\_mask} = 1 \ll (7 - (x \pmod 8))$.

2. **Word-Level Organization (Big-Endian Byte Packing)**:
   When writing a 32-bit word `data = 0xAAAAAAAA` to PMA `0x0088_0000`:
   ```rust
   memory[offset + 0] = (data >> 24) as u8; // Pixels  0..7
   memory[offset + 1] = (data >> 16) as u8; // Pixels  8..15
   memory[offset + 2] = (data >> 8) as u8;  // Pixels 16..23
   memory[offset + 3] = (data & 0xFF) as u8;// Pixels 24..31
   ```
   `0xAAAAAAAA` places `0xAA` into `memory[0]`, satisfying `assert_eq!(fb.memory[0], 0xAA)`.

3. **Lisp Macroinstruction Bit Ordering (LSB-first bitblt)**:
   In OpenGenera system sources (`og2/combined-release/sys.sct/window/ibitblt.lisp`), bitblt operations address bit 0 as the leftmost pixel ($x = 0$) within a word when using little-endian bitfield extraction (`ldb (byte 1 0)`).
   To support both perspectives seamlessly, `MerlinFramebuffer` implements:
   - `set_pixel(x, y, black)` and `get_pixel(x, y)` operating directly on the canonical byte buffer.
   - `write_word(addr, word)` and `read_word(pma)` packing/unpacking 32-bit words in big-endian byte sequence matching the hardware bus latches.
   - `get_word_pixels(word_idx) -> u32` providing direct access to the 32-bit raster word.

### 3.3 Display Polarity (Black-On-White / BOW Mode)

Symbolics Genera defaults to **Black-On-White (`:WHITE`)**:
- **`0` = White** (background).
- **`1` = Black** (foreground text, lines, cursor, glyphs).

When firmware initializes the console (`initialize-main-console` in `wired-screen.lisp`), it executes `%block-store-tag-and-pointer` with `0`, writing zero words across all 40,960 locations, resulting in an entirely white desktop.

An invertible polarity mode (`:BLACK`, White-on-Black) is supported by Genera for night viewing or inverted windows. The emulator should represent this via an enum:
```rust
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum DisplayPolarity {
    #[default]
    BlackOnWhite, // 0 = White, 1 = Black
    WhiteOnBlack, // 0 = Black, 1 = White
}
```

---

## 4. Dirty Tracking & Rendering Pipelines

### 4.1 160-Page Hardware Dirty Bitmask

An Ivory physical page consists of 256 words = 1024 bytes. Across the 163,840-byte framebuffer, there are exactly 160 pages:
$$\text{Page Count} = \frac{163,840}{1024} = 160\text{ pages}$$

For optimal host texture updates, the emulator tracks dirty pages using a compact 160-bit bitmask:
```rust
pub struct PageDirtyMask {
    pub words: [u64; 3], // 3 * 64 = 192 bits (bits 0..159 utilized)
}
```
Page indexing for any byte offset $B \in [0, 163839]$:
$$\text{page\_idx} = \lfloor B / 1024 \rfloor = B \gg 10$$
Setting dirty bit for page $P \in [0, 159]$:
$$\text{words}[P / 64] \mathrel{|}= (1\text{u64} \ll (P \pmod{64}))$$
Checking if page $P$ is dirty:
$$(\text{words}[P / 64] \ \& \ (1\text{u64} \ll (P \pmod{64}))) \ne 0$$

### 4.2 Page-to-Scanline Geometry

Because each scanline is 160 bytes and each page is 1024 bytes:
$$\frac{1024}{160} = 6.4\text{ scanlines per page}$$
$$\text{LCM}(160, 1024) = 5120\text{ bytes} = 5\text{ pages} = 32\text{ scanlines}$$
Thus, every group of 5 Ivory pages maps to exactly 32 screen scanlines without fractional byte remainders. There are exactly 32 such 5-page groups ($32 \times 5 = 160$ pages, $32 \times 32 = 1024$ scanlines).

### 4.3 1024-Line Scanline Dirty Array

To maintain 100% backward compatibility with existing tests (`assert!(fb.dirty_lines[0])`, `assert!(fb.dirty_lines[50])`, etc.), the framebuffer also maintains:
```rust
pub dirty_lines: [bool; FB_HEIGHT], // [bool; 1024]
```
Whenever `set_pixel(x, y, ...)` or `write_word(pma, ...)` is called:
- The affected scanline(s) are marked dirty in `dirty_lines`.
- The affected page(s) are marked dirty in `dirty_pages_mask`.

### 4.4 Netpbm P4 Bit-Exact Snapshot Export

A major structural observation is that the memory layout of `MerlinFramebuffer` ($1280 \times 1024$, 160 bytes per scanline, bit 7 = leftmost pixel, 0 = White, 1 = Black) is **100% bitwise identical** to the standard **Netpbm Binary PBM (P4)** image format!

To produce an instant screenshot of the current framebuffer:
```rust
pub fn dump_pbm(&self) -> Vec<u8> {
    let header = format!("P4\n{} {}\n", FB_WIDTH, FB_HEIGHT);
    let mut out = Vec::with_capacity(header.len() + FB_TOTAL_BYTES);
    out.extend_from_slice(header.as_bytes());
    out.extend_from_slice(&self.memory);
    out
}
```
This enables zero-overhead headless test assertions and instant visual inspection in CI environments using standard host image viewers (`feh`, `display`, `gimp`) or hash comparison against golden test frames without external crate dependencies.

---

## 5. Complete Technical Specification for `hw/framebuffer.rs`

Below is the complete, idiomatic Rust design for `crates/xl1200-emu/src/hw/framebuffer.rs`:

```rust
//! Symbolics XL1200 / Merlin Physical Monochrome Video Framebuffer (1280x1024).
//!
//! Maps physical addresses `0x0088_0000` to `0x008A_7FFF` (PMA) in Zone 31 (VMA=PMA).
//! Footprint: 40,960 32-bit words (163,840 bytes, exactly 160 256-word Ivory pages).
//! Scanline stride: 40 32-bit words (160 bytes) per scanline.
//! Pixel polarity: Black-On-White (0 = White, 1 = Black).

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};

pub const FB_BASE_ADDR: u32 = 0x0088_0000;
pub const FB_END_ADDR: u32 = 0x008A_7FFF;
pub const FB_WIDTH: usize = 1280;
pub const FB_HEIGHT: usize = 1024;
pub const FB_STRIDE_WORDS: usize = 40;
pub const FB_STRIDE_BYTES: usize = 160;
pub const FB_TOTAL_WORDS: usize = FB_STRIDE_WORDS * FB_HEIGHT; // 40,960 words
pub const FB_TOTAL_BYTES: usize = FB_STRIDE_BYTES * FB_HEIGHT; // 163,840 bytes
pub const FB_PAGE_COUNT: usize = 160; // 160 pages of 256 words (1024 bytes)

/// Display polarity configuration for video rendering.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum DisplayPolarity {
    #[default]
    BlackOnWhite, // 0 = White (background), 1 = Black (ink)
    WhiteOnBlack, // 0 = Black (background), 1 = White (ink)
}

/// 160-bit dirty page mask tracking modified 256-word Ivory pages.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct PageDirtyMask {
    pub bits: [u64; 3], // 3 * 64 = 192 bits (0..159 used)
}

impl PageDirtyMask {
    pub fn new() -> Self {
        Self::default()
    }

    #[inline]
    pub fn mark_dirty(&mut self, page_idx: usize) {
        if page_idx < FB_PAGE_COUNT {
            self.bits[page_idx / 64] |= 1u64 << (page_idx % 64);
        }
    }

    #[inline]
    pub fn is_dirty(&self, page_idx: usize) -> bool {
        if page_idx < FB_PAGE_COUNT {
            (self.bits[page_idx / 64] & (1u64 << (page_idx % 64))) != 0
        } else {
            false
        }
    }

    pub fn clear(&mut self) {
        self.bits = [0u64; 3];
    }

    pub fn any_dirty(&self) -> bool {
        self.bits[0] != 0 || self.bits[1] != 0 || (self.bits[2] & 0xFFFF_FFFF) != 0
    }

    pub fn count_dirty(&self) -> usize {
        (self.bits[0].count_ones()
            + self.bits[1].count_ones()
            + (self.bits[2] & 0xFFFF_FFFF).count_ones()) as usize
    }
}

/// Physical 1280x1024 1-bit monochrome video framebuffer.
#[derive(Debug, Clone)]
pub struct MerlinFramebuffer {
    /// Contiguous 163,840-byte raster memory array.
    pub memory: [u8; FB_TOTAL_BYTES],
    /// 1024-element dirty scanline flags (for backward-compatible line tests).
    pub dirty_lines: [bool; FB_HEIGHT],
    /// 160-bit dirty page bitmask (for hardware page tracking & texture upload).
    pub dirty_pages: PageDirtyMask,
    /// Video display polarity.
    pub polarity: DisplayPolarity,
}

impl Default for MerlinFramebuffer {
    fn default() -> Self {
        Self {
            memory: [0u8; FB_TOTAL_BYTES],
            dirty_lines: [false; FB_HEIGHT],
            dirty_pages: PageDirtyMask::new(),
            polarity: DisplayPolarity::BlackOnWhite,
        }
    }
}

impl MerlinFramebuffer {
    pub fn new() -> Self {
        Self::default()
    }

    /// Reset all video memory to white (0x00) and clear dirty flags.
    pub fn reset(&mut self) {
        self.memory.fill(0);
        self.dirty_lines.fill(false);
        self.dirty_pages.clear();
        self.polarity = DisplayPolarity::BlackOnWhite;
    }

    /// Check if a physical address falls within the framebuffer window.
    #[inline]
    pub fn contains_pma(pma: u32) -> bool {
        (FB_BASE_ADDR..=FB_END_ADDR).contains(&pma)
    }

    /// Set a single pixel state at (x, y).
    /// black: true = black ink (1), false = white background (0).
    pub fn set_pixel(&mut self, x: usize, y: usize, black: bool) {
        if x >= FB_WIDTH || y >= FB_HEIGHT {
            return;
        }
        let line_offset = y * FB_STRIDE_BYTES;
        let byte_offset = line_offset + (x / 8);
        let bit_mask = 1 << (7 - (x % 8));

        if black {
            self.memory[byte_offset] |= bit_mask;
        } else {
            self.memory[byte_offset] &= !bit_mask;
        }

        self.dirty_lines[y] = true;
        self.dirty_pages.mark_dirty(byte_offset / 1024);
    }

    /// Read a single pixel state at (x, y).
    /// Returns true if black (1), false if white (0).
    #[inline]
    pub fn get_pixel(&self, x: usize, y: usize) -> bool {
        if x >= FB_WIDTH || y >= FB_HEIGHT {
            return false;
        }
        let line_offset = y * FB_STRIDE_BYTES;
        let byte_offset = line_offset + (x / 8);
        let bit_mask = 1 << (7 - (x % 8));
        (self.memory[byte_offset] & bit_mask) != 0
    }

    /// Read a 40-bit tagged word from the framebuffer at PMA.
    /// Tagged as DataType::Fixnum with CdrCode::Next.
    pub fn read_word(&self, pma: u32) -> Option<Word> {
        if !Self::contains_pma(pma) {
            return None;
        }
        let offset = (pma - FB_BASE_ADDR) as usize;
        if offset + 3 >= FB_TOTAL_BYTES {
            return None;
        }
        let data = ((self.memory[offset] as u32) << 24)
            | ((self.memory[offset + 1] as u32) << 16)
            | ((self.memory[offset + 2] as u32) << 8)
            | (self.memory[offset + 3] as u32);
        Some(Word::new(CdrCode::Next, DataType::Fixnum, data))
    }

    /// Write a 40-bit tagged word to the framebuffer at physical address.
    /// Supports both Address and u32 PMA.
    pub fn write_word(&mut self, addr: Address, word: Word) -> bool {
        self.write_word_pma(addr.as_u32(), word)
    }

    /// Write a 40-bit tagged word to the framebuffer at physical PMA.
    pub fn write_word_pma(&mut self, pma: u32, word: Word) -> bool {
        if !Self::contains_pma(pma) {
            return false;
        }
        let offset = (pma - FB_BASE_ADDR) as usize;
        if offset + 3 >= FB_TOTAL_BYTES {
            return false;
        }
        let data = word.data();
        self.memory[offset] = (data >> 24) as u8;
        self.memory[offset + 1] = (data >> 16) as u8;
        self.memory[offset + 2] = (data >> 8) as u8;
        self.memory[offset + 3] = data as u8;

        let line_start = offset / FB_STRIDE_BYTES;
        let line_end = (offset + 3) / FB_STRIDE_BYTES;
        if line_start < FB_HEIGHT {
            self.dirty_lines[line_start] = true;
        }
        if line_end < FB_HEIGHT && line_end != line_start {
            self.dirty_lines[line_end] = true;
        }

        let page_start = offset / 1024;
        let page_end = (offset + 3) / 1024;
        self.dirty_pages.mark_dirty(page_start);
        if page_end != page_start && page_end < FB_PAGE_COUNT {
            self.dirty_pages.mark_dirty(page_end);
        }

        true
    }

    /// Clear all dirty line and page flags after presenting a frame.
    pub fn clear_dirty(&mut self) {
        self.dirty_lines.fill(false);
        self.dirty_pages.clear();
    }

    /// Convert a 1-bit pixel into 32-bit RGBA according to current polarity.
    #[inline]
    pub fn pixel_to_rgba(&self, black: bool) -> u32 {
        match self.polarity {
            DisplayPolarity::BlackOnWhite => {
                if black {
                    0x0000_00FF // Black
                } else {
                    0xFFFF_FFFF // White
                }
            }
            DisplayPolarity::WhiteOnBlack => {
                if black {
                    0xFFFF_FFFF // White
                } else {
                    0x0000_00FF // Black
                }
            }
        }
    }

    /// Render the entire framebuffer into a 32-bit RGBA destination buffer.
    pub fn render_rgba(&self, dest: &mut [u32]) {
        assert!(dest.len() >= FB_WIDTH * FB_HEIGHT);
        for y in 0..FB_HEIGHT {
            let line_offset = y * FB_STRIDE_BYTES;
            let dest_offset = y * FB_WIDTH;
            for byte_idx in 0..FB_STRIDE_BYTES {
                let byte = self.memory[line_offset + byte_idx];
                let px_base = dest_offset + byte_idx * 8;
                for bit in 0..8 {
                    let is_black = (byte & (1 << (7 - bit))) != 0;
                    dest[px_base + bit] = self.pixel_to_rgba(is_black);
                }
            }
        }
    }

    /// Export framebuffer memory as a Netpbm binary PBM (P4) image.
    pub fn dump_pbm(&self) -> Vec<u8> {
        let header = format!("P4\n{} {}\n", FB_WIDTH, FB_HEIGHT);
        let mut out = Vec::with_capacity(header.len() + FB_TOTAL_BYTES);
        out.extend_from_slice(header.as_bytes());
        out.extend_from_slice(&self.memory);
        out
    }
}
```

---

## 6. Integration into `HardwareManager` (`hw/mod.rs`)

### 6.1 Struct Definition & Registration

In `crates/xl1200-emu/src/hw/mod.rs`:
1. Add module declaration:
   ```rust
   pub mod framebuffer;
   pub use framebuffer::{
       DisplayPolarity, MerlinFramebuffer, PageDirtyMask, FB_BASE_ADDR, FB_END_ADDR,
       FB_HEIGHT, FB_PAGE_COUNT, FB_STRIDE_BYTES, FB_STRIDE_WORDS, FB_TOTAL_BYTES,
       FB_TOTAL_WORDS, FB_WIDTH,
   };
   ```
2. Add `framebuffer` field to `HardwareManager`:
   ```rust
   pub struct HardwareManager {
       pub scsi: RefCell<Wd33c93Controller>,
       pub esdi: RefCell<MerlinEsdiStub>,
       pub ibus: RefCell<MerlinIBusCsr>,
       pub framebuffer: RefCell<MerlinFramebuffer>,
       pub interrupt_pending: Cell<bool>,
   }
   ```
3. Update `Default` implementation:
   ```rust
   impl Default for HardwareManager {
       fn default() -> Self {
           let scsi = Wd33c93Controller::default();
           let interrupt_pending = scsi.interrupt_asserted;
           Self {
               scsi: RefCell::new(scsi),
               esdi: RefCell::new(MerlinEsdiStub::default()),
               ibus: RefCell::new(MerlinIBusCsr::default()),
               framebuffer: RefCell::new(MerlinFramebuffer::default()),
               interrupt_pending: Cell::new(interrupt_pending),
           }
       }
   }
   ```

### 6.2 Address Interconnect & Dispatching

1. Update `is_hardware_address(&self, pma: u32) -> bool`:
   ```rust
   #[inline]
   pub fn is_hardware_address(&self, pma: u32) -> bool {
       matches!(
           pma,
           WD33C93_SASR_ADDR
               | WD33C93_SCMD_ADDR
               | MERLIN_SCSI_DMA_ADDR
               | MERLIN_INT_ACK_ADDR
               | MERLIN_IBUS_CSR_ADDR
               | MERLIN_ESDI_CSR_ADDR
       ) || MerlinFramebuffer::contains_pma(pma)
   }
   ```

2. Update `read_word(&self, pma: u32) -> Option<Word>`:
   ```rust
   pub fn read_word(&self, pma: u32) -> Option<Word> {
       match pma {
           WD33C93_SASR_ADDR => {
               let asr = self.scsi.borrow().read_sasr();
               Some(Word::new(CdrCode::Next, DataType::Fixnum, asr as u32))
           }
           WD33C93_SCMD_ADDR => {
               let val = self.scsi.borrow_mut().read_scmd();
               if !self.scsi.borrow().interrupt_asserted {
                   self.interrupt_pending.set(false);
               }
               Some(Word::new(CdrCode::Next, DataType::Fixnum, val as u32))
           }
           MERLIN_SCSI_DMA_ADDR => {
               let val = self.scsi.borrow().dma_byte_count;
               Some(Word::new(CdrCode::Next, DataType::Fixnum, val))
           }
           MERLIN_INT_ACK_ADDR => Some(Word::new(CdrCode::Next, DataType::Fixnum, 0)),
           MERLIN_IBUS_CSR_ADDR => {
               let val = self.ibus.borrow_mut().read_csr();
               Some(Word::new(CdrCode::Next, DataType::Fixnum, val))
           }
           MERLIN_ESDI_CSR_ADDR => {
               let val = self.esdi.borrow_mut().read_csr();
               Some(Word::new(CdrCode::Next, DataType::Fixnum, val))
           }
           _ if MerlinFramebuffer::contains_pma(pma) => {
               self.framebuffer.borrow().read_word(pma)
           }
           _ => None,
       }
   }
   ```

3. Update `write_word(&self, pma: u32, word: Word, ram: &mut HashMap<u32, Word>) -> bool`:
   ```rust
   pub fn write_word(&self, pma: u32, word: Word, ram: &mut HashMap<u32, Word>) -> bool {
       match pma {
           WD33C93_SASR_ADDR => {
               self.scsi.borrow_mut().write_sasr((word.data() & 0x1F) as u8);
               true
           }
           WD33C93_SCMD_ADDR => {
               self.scsi.borrow_mut().write_scmd_byte((word.data() & 0xFF) as u8);
               if self.scsi.borrow().interrupt_asserted {
                   self.interrupt_pending.set(true);
               }
               true
           }
           MERLIN_SCSI_DMA_ADDR => {
               let mut scsi = self.scsi.borrow_mut();
               scsi.dma_byte_count = word.data();
               if scsi.dma_byte_count > 0 && !scsi.data_fifo.is_empty() {
                   let dest = Address(scsi.dma_buffer_addr);
                   scsi.transfer_dma_to_memory(ram, dest);
               }
               true
           }
           MERLIN_INT_ACK_ADDR => {
               self.scsi.borrow_mut().interrupt_asserted = false;
               self.interrupt_pending.set(false);
               true
           }
           MERLIN_IBUS_CSR_ADDR => {
               self.ibus.borrow_mut().write_csr(word.data());
               true
           }
           MERLIN_ESDI_CSR_ADDR => {
               self.esdi.borrow_mut().write_csr(word.data());
               true
           }
           _ if MerlinFramebuffer::contains_pma(pma) => {
               self.framebuffer.borrow_mut().write_word_pma(pma, word)
           }
           _ => false,
       }
   }
   ```

4. Update `reset(&self)`:
   ```rust
   pub fn reset(&self) {
       self.scsi.borrow_mut().reset();
       self.esdi.borrow_mut().reset();
       self.ibus.borrow_mut().reset();
       self.framebuffer.borrow_mut().reset();
       self.interrupt_pending.set(self.scsi.borrow().interrupt_asserted);
   }
   ```

---

## 7. Verification & Testing Strategy

### 7.1 Automated Test Suites Coverage

The implementation of `framebuffer.rs` and its `HardwareManager` integration directly satisfies and fortifies:
1. **Tier 1 Unit Tests (`standalone_tier1_tests.rs`)**:
   - `test_tier1_f10_framebuffer_address_range`: Asserts `0x00880000`, `0x008A7FFF`, and 163,840 bytes.
   - `test_tier1_f10_framebuffer_stride_dimensions`: Asserts 1280, 1024, 40 words, 160 bytes.
   - `test_tier1_f10_framebuffer_set_and_get_pixel`: Sets/gets coordinates $(100, 200)$.
   - `test_tier1_f10_framebuffer_bow_polarity`: Asserts `memory[0] & 0x80 == 0x80`.
   - `test_tier1_f10_framebuffer_write_word_and_dirty_line`: Asserts `0xAAAAAAAA` sets line 0 dirty and `memory[0] == 0xAA`.
   - `test_tier1_f17_framebuffer_draw_character_glyph`: Asserts $8 \times 8$ glyph blitting.
   - `test_tier1_f17_framebuffer_dirty_tracking_on_render`: Asserts dirty tracking isolation on line 50.
2. **Tier 2 Boundary Tests (`standalone_tier2_boundaries_tests.rs`)**:
   - `test_tier2_f10_framebuffer_pixel_out_of_bounds_ignored`: Asserts $(1280, 1024)$ does not panic or mark dirty.
   - `test_tier2_f10_framebuffer_corner_pixels`: Asserts four corners $(0, 0)$, $(1279, 0)$, $(0, 1023)$, $(1279, 1023)$.
   - `test_tier2_f10_framebuffer_write_word_out_of_range`: Asserts `FB_END_ADDR + 1` returns false.
   - `test_tier2_f10_framebuffer_write_word_at_exact_end`: Asserts `FB_END_ADDR - 3` succeeds and marks line 1023 and page 159 dirty.
   - `test_tier2_f10_framebuffer_scanline_dirty_isolation`: Asserts line 5 dirty without dirtying line 4 or 6.
3. **Tier 3 Combination Tests (`standalone_tier3_combinations_tests.rs`)**:
   - `test_tier3_combo_08_slb_keyboard_packet_and_framebuffer_glyph_render`
   - `test_tier3_combo_09_framebuffer_dirty_tracking_and_diagnostic_emission`
   - `test_tier3_combo_14_authentic_rom_reset_and_framebuffer_memory_isolation`
4. **Tier 4 Scenario Tests (`standalone_tier4_scenarios_tests.rs`)**:
   - `test_tier4_scenario_05_workstation_video_framebuffer_and_slb_session`
   - Scenario 10 full machine boot.

### 7.2 Additional Recommended Unit Tests for Milestone 3

1. **Zone 31 VMA Read/Write Transparency Test**:
   Write a word to `0xF888_0000` via `bus.write_word(Address(0xF888_0000), word)` and assert that `hw.framebuffer.borrow().read_word(0x0088_0000)` returns the same word tagged as `DataType::Fixnum`.
2. **160-Page Dirty Bitmask Validation Test**:
   Write to `FB_BASE_ADDR + 1024 * K` and assert that only bit $K$ in `dirty_pages` is set.
3. **PBM Export Roundtrip Test**:
   Draw a diagonal line across the screen, call `fb.dump_pbm()`, parse the header `"P4\n1280 1024\n"`, and assert exact byte matching.
4. **Register Isolation Test**:
   Write to `WD33C93_SASR_ADDR` (`0x00884001`) and assert that `fb.read_word(0x00884000)` does not return SASR data.

---

## 8. Summary of Actionable Next Steps

1. Create `crates/xl1200-emu/src/hw/framebuffer.rs` with the specified `MerlinFramebuffer`, `PageDirtyMask`, and constants.
2. Integrate `framebuffer` into `HardwareManager` in `crates/xl1200-emu/src/hw/mod.rs`.
3. Update `crates/xl1200-emu/tests/standalone_harness/mod.rs` to re-export `MerlinFramebuffer` from `crate::hw::framebuffer` instead of defining a duplicate mock.
4. Run `cargo test --package xl1200-emu` to confirm 100% test pass rate with zero regressions.
