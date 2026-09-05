//! Symbolics XL1200 / Merlin Physical Monochrome Video Framebuffer (1280x1024).
//!
//! Maps physical addresses `0x0088_0000` to `0x008A_7FFF` (PMA) in Zone 31 (VMA=PMA).
//! Footprint: 40,960 32-bit words (163,840 bytes, exactly 160 256-word Ivory pages).
//! Scanline stride: 40 32-bit words (160 bytes) per scanline.
//! Pixel polarity: Black-On-White (0 = White background, 1 = Black ink).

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

    /// Read a 40-bit tagged word from the framebuffer at Address.
    pub fn read_word_addr(&self, addr: Address) -> Option<Word> {
        self.read_word(addr.as_u32())
    }

    /// Write a 40-bit tagged word to the framebuffer at physical address.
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
        if page_start < FB_PAGE_COUNT {
            self.dirty_pages.mark_dirty(page_start);
        }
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

    /// Check if a scanline is marked dirty.
    #[inline]
    pub fn is_line_dirty(&self, y: usize) -> bool {
        if y < FB_HEIGHT {
            self.dirty_lines[y]
        } else {
            false
        }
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
