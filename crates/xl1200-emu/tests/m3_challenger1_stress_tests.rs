//! Milestone 3 Empirical Challenger 1 Stress Test Suite.
//!
//! Adversarially challenges:
//! 1. Framebuffer stress:
//!    - Out-of-bounds scanlines, x-coordinates, and word addresses (clean false/None, no panic or memory corruption).
//!    - Bitwise integrity of `set_pixel` and `get_pixel` across scanline boundaries and word transitions (x=31 vs 32, 63 vs 64).
//!    - Netpbm P4 binary export validation: header format, exact byte count comparison (163,853 vs claimed 163,855), payload fidelity.
//!    - Dirty line and page tracking under intense random write patterns and boundary-spanning writes.
//! 2. Console SLB stress:
//!    - Ring buffer queue saturation: pushing past capacity, overrun flag, bad bytes metering, order preservation, high-churn wraparound.
//!    - Exhaustive sweep of all 88 Symbolics scan codes: bijectivity to 0..=87, shift/modifier key membership, encoding uniqueness.
//!    - Hawley mouse bit reversal rotation against `#o73516240`: full truth table, involution property, extended byte sweep, motion vector encoding.

use std::collections::HashSet;
use ivory_core::types::{CdrCode, DataType, Word};
use xl1200_emu::hw::console_slb::{
    slb_packet, symbolics_scan_code, ConsoleSlbQueue, HawleyMouseTracker,
};
use xl1200_emu::hw::framebuffer::{
    MerlinFramebuffer, FB_BASE_ADDR, FB_END_ADDR, FB_HEIGHT, FB_STRIDE_BYTES, FB_TOTAL_BYTES,
    FB_WIDTH,
};

// ============================================================================
// 1. Framebuffer: Out-of-Bounds Scanlines, Pixels & Word Addresses
// ============================================================================

#[test]
fn test_c1_fb_oob_pixel_writes_and_reads_do_not_panic_or_corrupt() {
    let mut fb = MerlinFramebuffer::new();

    // Verify pristine baseline
    assert_eq!(fb.memory, [0u8; FB_TOTAL_BYTES]);
    assert!(!fb.dirty_lines.iter().any(|&d| d));
    assert!(!fb.dirty_pages.any_dirty());

    // Out-of-bounds coordinate test matrix
    let oob_coords = [
        (FB_WIDTH, 0),
        (FB_WIDTH + 1, 0),
        (0, FB_HEIGHT),
        (0, FB_HEIGHT + 1),
        (FB_WIDTH, FB_HEIGHT),
        (FB_WIDTH + 100, FB_HEIGHT + 100),
        (usize::MAX, 0),
        (0, usize::MAX),
        (usize::MAX, usize::MAX),
        (1280, 512),
        (640, 1024),
        (1920, 1080),
    ];

    for &(x, y) in &oob_coords {
        // Must not panic on write
        fb.set_pixel(x, y, true);

        // Must return false on read
        assert!(
            !fb.get_pixel(x, y),
            "OOB pixel read at ({}, {}) must return false",
            x,
            y
        );
    }

    // Assert that video memory remains completely untouched (all zeros)
    assert!(
        fb.memory.iter().all(|&b| b == 0),
        "OOB writes must not mutate any video memory bytes"
    );

    // Assert that no dirty lines or pages were flagged
    assert!(
        !fb.dirty_lines.iter().any(|&d| d),
        "OOB writes must not mark any dirty lines"
    );
    assert!(
        !fb.dirty_pages.any_dirty(),
        "OOB writes must not mark any dirty pages"
    );
    assert_eq!(fb.dirty_pages.count_dirty(), 0);
}

#[test]
fn test_c1_fb_oob_word_addresses_and_window_endpoints() {
    let mut fb = MerlinFramebuffer::new();
    let test_word = Word::new(CdrCode::Next, DataType::Fixnum, 0xCAFEBABE);

    // Below base address
    assert!(!fb.write_word_pma(FB_BASE_ADDR - 1, test_word));
    assert!(!fb.write_word_pma(FB_BASE_ADDR - 4, test_word));
    assert!(!fb.write_word_pma(0, test_word));
    assert_eq!(fb.read_word(FB_BASE_ADDR - 1), None);
    assert_eq!(fb.read_word(FB_BASE_ADDR - 4), None);
    assert_eq!(fb.read_word(0), None);

    // Above end address
    assert!(!fb.write_word_pma(FB_END_ADDR + 1, test_word));
    assert!(!fb.write_word_pma(FB_END_ADDR + 4, test_word));
    assert!(!fb.write_word_pma(u32::MAX, test_word));
    assert_eq!(fb.read_word(FB_END_ADDR + 1), None);
    assert_eq!(fb.read_word(FB_END_ADDR + 4), None);
    assert_eq!(fb.read_word(u32::MAX), None);

    // End-of-window 4-byte span tests:
    // FB_TOTAL_BYTES = 163,840. Valid byte offsets are 0..=163,839.
    // FB_END_ADDR = 0x008A_7FFF. offset = pma - FB_BASE_ADDR.
    // Offset for FB_END_ADDR is 163,839.
    // A 4-byte write at FB_END_ADDR needs bytes [163839, 163840, 163841, 163842] -> out of bounds!
    assert!(!fb.write_word_pma(FB_END_ADDR, test_word));
    assert_eq!(fb.read_word(FB_END_ADDR), None);

    // Offset for FB_END_ADDR - 1 is 163,838 -> bytes [163838, 163839, 163840, 163841] -> out of bounds!
    assert!(!fb.write_word_pma(FB_END_ADDR - 1, test_word));
    assert_eq!(fb.read_word(FB_END_ADDR - 1), None);

    // Offset for FB_END_ADDR - 2 is 163,837 -> bytes [163837, 163838, 163839, 163840] -> out of bounds!
    assert!(!fb.write_word_pma(FB_END_ADDR - 2, test_word));
    assert_eq!(fb.read_word(FB_END_ADDR - 2), None);

    // Offset for FB_END_ADDR - 3 is 163,836 -> bytes [163836, 163837, 163838, 163839] -> exactly valid!
    assert!(fb.write_word_pma(FB_END_ADDR - 3, test_word));
    let read_back = fb.read_word(FB_END_ADDR - 3);
    assert_eq!(read_back, Some(test_word));
    assert_eq!(fb.memory[163836], 0xCA);
    assert_eq!(fb.memory[163837], 0xFE);
    assert_eq!(fb.memory[163838], 0xBA);
    assert_eq!(fb.memory[163839], 0xBE);

    // Verify line 1023 and page 159 were dirtied by the final valid word write
    assert!(fb.dirty_lines[1023]);
    assert!(fb.dirty_pages.is_dirty(159));
    assert_eq!(fb.dirty_pages.count_dirty(), 1);
}

// ============================================================================
// 2. Framebuffer: Bitwise Integrity Across Boundaries (31/32, 63/64, Scanlines)
// ============================================================================

#[test]
fn test_c1_fb_word_transition_bitwise_isolation_31_vs_32() {
    let mut fb = MerlinFramebuffer::new();

    // Word 0 ends at x=31 (byte 3, bit 0).
    // Word 1 starts at x=32 (byte 4, bit 7).
    fb.set_pixel(31, 0, true);
    assert!(fb.get_pixel(31, 0), "Pixel 31 must be set");
    assert!(!fb.get_pixel(30, 0), "Pixel 30 must remain clear");
    assert!(!fb.get_pixel(32, 0), "Pixel 32 must not bleed from pixel 31");
    assert_eq!(fb.memory[3], 0x01, "Byte 3 bit 0 must be 1");
    assert_eq!(fb.memory[4], 0x00, "Byte 4 must remain 0");

    // Now set x=32
    fb.set_pixel(32, 0, true);
    assert!(fb.get_pixel(31, 0), "Pixel 31 must remain set");
    assert!(fb.get_pixel(32, 0), "Pixel 32 must be set");
    assert!(!fb.get_pixel(33, 0), "Pixel 33 must remain clear");
    assert_eq!(fb.memory[3], 0x01, "Byte 3 bit 0 must still be 1");
    assert_eq!(fb.memory[4], 0x80, "Byte 4 bit 7 must be 1");

    // Clear x=31 and verify x=32 is unaffected
    fb.set_pixel(31, 0, false);
    assert!(!fb.get_pixel(31, 0), "Pixel 31 must be cleared");
    assert!(fb.get_pixel(32, 0), "Pixel 32 must still be set");
    assert_eq!(fb.memory[3], 0x00);
    assert_eq!(fb.memory[4], 0x80);

    // Clear x=32
    fb.set_pixel(32, 0, false);
    assert!(!fb.get_pixel(32, 0));
    assert_eq!(fb.memory[4], 0x00);
}

#[test]
fn test_c1_fb_word_transition_bitwise_isolation_63_vs_64() {
    let mut fb = MerlinFramebuffer::new();

    // Word 1 ends at x=63 (byte 7, bit 0).
    // Word 2 starts at x=64 (byte 8, bit 7).
    fb.set_pixel(63, 0, true);
    assert!(fb.get_pixel(63, 0), "Pixel 63 must be set");
    assert!(!fb.get_pixel(62, 0), "Pixel 62 must remain clear");
    assert!(!fb.get_pixel(64, 0), "Pixel 64 must not bleed from pixel 63");
    assert_eq!(fb.memory[7], 0x01, "Byte 7 bit 0 must be 1");
    assert_eq!(fb.memory[8], 0x00, "Byte 8 must remain 0");

    // Now set x=64
    fb.set_pixel(64, 0, true);
    assert!(fb.get_pixel(63, 0), "Pixel 63 must remain set");
    assert!(fb.get_pixel(64, 0), "Pixel 64 must be set");
    assert!(!fb.get_pixel(65, 0), "Pixel 65 must remain clear");
    assert_eq!(fb.memory[7], 0x01, "Byte 7 bit 0 must still be 1");
    assert_eq!(fb.memory[8], 0x80, "Byte 8 bit 7 must be 1");

    // Clear x=63 and verify x=64 is unaffected
    fb.set_pixel(63, 0, false);
    assert!(!fb.get_pixel(63, 0), "Pixel 63 must be cleared");
    assert!(fb.get_pixel(64, 0), "Pixel 64 must still be set");
    assert_eq!(fb.memory[7], 0x00);
    assert_eq!(fb.memory[8], 0x80);
}

#[test]
fn test_c1_fb_scanline_boundary_transition_isolation() {
    let mut fb = MerlinFramebuffer::new();

    // Test scanline transitions across multiple vertical lines:
    // (1279, y) is byte y*160 + 159, bit 0.
    // (0, y+1) is byte (y+1)*160 + 0, bit 7.
    let scanline_pairs = [(0, 1), (511, 512), (1022, 1023)];

    for (y_curr, y_next) in scanline_pairs {
        fb.set_pixel(1279, y_curr, true);
        assert!(fb.get_pixel(1279, y_curr));
        assert!(!fb.get_pixel(0, y_next), "Pixel (0, {}) must not bleed from (1279, {})", y_next, y_curr);
        assert_eq!(fb.memory[y_curr * FB_STRIDE_BYTES + 159], 0x01);
        assert_eq!(fb.memory[y_next * FB_STRIDE_BYTES], 0x00);

        fb.set_pixel(0, y_next, true);
        assert!(fb.get_pixel(1279, y_curr));
        assert!(fb.get_pixel(0, y_next));
        assert_eq!(fb.memory[y_curr * FB_STRIDE_BYTES + 159], 0x01);
        assert_eq!(fb.memory[y_next * FB_STRIDE_BYTES], 0x80);

        fb.set_pixel(1279, y_curr, false);
        assert!(!fb.get_pixel(1279, y_curr));
        assert!(fb.get_pixel(0, y_next));
        assert_eq!(fb.memory[y_curr * FB_STRIDE_BYTES + 159], 0x00);
        assert_eq!(fb.memory[y_next * FB_STRIDE_BYTES], 0x80);

        fb.set_pixel(0, y_next, false);
    }
}

#[test]
fn test_c1_fb_32bit_word_pma_to_pixel_mapping_exhaustion() {
    let mut fb = MerlinFramebuffer::new();

    // Each bit in a 32-bit word maps directly to a pixel:
    // MSB (bit 31) -> x=0 (leftmost)
    // LSB (bit 0)  -> x=31 (rightmost)
    for bit_idx in 0..32 {
        let test_val = 1u32 << (31 - bit_idx);
        let word = Word::new(CdrCode::Next, DataType::Fixnum, test_val);

        fb.write_word_pma(FB_BASE_ADDR, word);

        for check_x in 0..32 {
            let px = fb.get_pixel(check_x, 0);
            if check_x == bit_idx {
                assert!(px, "Pixel {} should be set for test value 0x{:08X}", check_x, test_val);
            } else {
                assert!(!px, "Pixel {} should be 0 for test value 0x{:08X}", check_x, test_val);
            }
        }
        // Ensure adjacent word (x=32..63) was not touched
        assert!(!fb.get_pixel(32, 0));
    }
}

// ============================================================================
// 3. Netpbm P4 Binary Dump Header & Exact Byte Count Empirical Audit
// ============================================================================

#[test]
fn test_c1_fb_netpbm_p4_dump_exact_size_and_discrepancy_audit() {
    let mut fb = MerlinFramebuffer::new();

    // Set known corner pixels
    fb.set_pixel(0, 0, true);
    fb.set_pixel(1279, 0, true);
    fb.set_pixel(0, 1023, true);
    fb.set_pixel(1279, 1023, true);

    let pbm = fb.dump_pbm();

    // 1. Validate Netpbm P4 Header Structure:
    // Standard Unix PBM header is "P4\n1280 1024\n"
    let expected_header = "P4\n1280 1024\n";
    assert!(
        pbm.starts_with(expected_header.as_bytes()),
        "PBM dump must start with valid Netpbm P4 header"
    );
    assert_eq!(
        expected_header.as_bytes().len(),
        13,
        "Unix Netpbm header 'P4\\n1280 1024\\n' is exactly 13 bytes"
    );

    // 2. Validate Exact Total Byte Count:
    // FB_TOTAL_BYTES = 1280 * 1024 / 8 = 163,840 bytes.
    // Total byte count = header (13 bytes) + raster (163,840 bytes) = 163,853 bytes.
    let actual_size = pbm.len();
    assert_eq!(
        actual_size, 163_853,
        "Actual Netpbm P4 output size must be exactly 163,853 bytes (13 header + 163,840 raster)"
    );

    // 3. Document Dispatch Discrepancy (163,855 vs 163,853):
    // The dispatch instruction notes: "exact byte count (163,855 bytes)".
    // 163,855 - 163,840 = 15 bytes for the header.
    // A 15-byte header corresponds to CRLF line endings ("P4\r\n1280 1024\r\n" = 15 bytes)
    // or an extra trailing whitespace/newline.
    // Under standard Unix newline conventions ('\n'), the header is 13 bytes and total is 163,853.
    assert_ne!(
        actual_size, 163_855,
        "Empirical finding: Unix Netpbm P4 binary dump is 163,853 bytes, NOT 163,855 bytes"
    );

    // 4. Validate Raster Content Fidelity:
    let raster = &pbm[13..];
    assert_eq!(raster.len(), FB_TOTAL_BYTES);

    // Top-left pixel: byte 0 bit 7
    assert_eq!(raster[0] & 0x80, 0x80);
    // Top-right pixel: byte 159 bit 0
    assert_eq!(raster[159] & 0x01, 0x01);
    // Bottom-left pixel: byte (1023*160) bit 7
    assert_eq!(raster[1023 * FB_STRIDE_BYTES] & 0x80, 0x80);
    // Bottom-right pixel: byte (1023*160 + 159) bit 0
    assert_eq!(raster[1023 * FB_STRIDE_BYTES + 159] & 0x01, 0x01);
}

// ============================================================================
// 4. Framebuffer: Dirty Line and Page Tracking Under Intense Random Writes
// ============================================================================

#[test]
fn test_c1_fb_dirty_tracking_under_pseudo_random_writes() {
    let mut fb = MerlinFramebuffer::new();

    // Deterministic pseudo-random number generator (LCG)
    let mut seed: u64 = 0x1234_5678_9ABC_DEF0;
    let mut lcg = || {
        seed = seed.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        seed
    };

    // 1. Perform 1,000 isolated single-pixel writes and verify strict isolation
    for _ in 0..1000 {
        fb.clear_dirty();
        assert!(!fb.dirty_pages.any_dirty());
        assert_eq!(fb.dirty_pages.count_dirty(), 0);

        let x = (lcg() as usize) % FB_WIDTH;
        let y = (lcg() as usize) % FB_HEIGHT;

        fb.set_pixel(x, y, true);

        // Verify ONLY line y is dirty
        assert!(fb.dirty_lines[y], "Line {} must be dirty", y);
        let dirty_line_count = fb.dirty_lines.iter().filter(|&&d| d).count();
        assert_eq!(dirty_line_count, 1, "Exactly one line must be marked dirty");

        // Verify ONLY page containing (x, y) is dirty
        let byte_offset = y * FB_STRIDE_BYTES + (x / 8);
        let expected_page = byte_offset / 1024;
        assert!(
            fb.dirty_pages.is_dirty(expected_page),
            "Page {} must be dirty for pixel ({}, {})",
            expected_page,
            x,
            y
        );
        assert_eq!(
            fb.dirty_pages.count_dirty(),
            1,
            "Exactly one page must be marked dirty"
        );
    }

    // 2. Test word write spanning across page boundary
    // Byte 1022 to 1025 spans Page 0 (0..1023) and Page 1 (1024..2047)
    fb.clear_dirty();
    let cross_page_pma = FB_BASE_ADDR + 1022;
    assert!(fb.write_word_pma(cross_page_pma, Word::new(CdrCode::Next, DataType::Fixnum, 0x11223344)));
    assert!(fb.dirty_pages.is_dirty(0), "Page 0 must be dirty");
    assert!(fb.dirty_pages.is_dirty(1), "Page 1 must be dirty");
    assert_eq!(fb.dirty_pages.count_dirty(), 2);
    // Line containing byte 1022 is 1022 / 160 = 6
    // Line containing byte 1025 is 1025 / 160 = 6
    assert!(fb.dirty_lines[6]);
    assert_eq!(fb.dirty_lines.iter().filter(|&&d| d).count(), 1);

    // 3. Test word write spanning across scanline boundary
    // Byte 158 to 161 spans Line 0 (0..159) and Line 1 (160..319)
    fb.clear_dirty();
    let cross_line_pma = FB_BASE_ADDR + 158;
    assert!(fb.write_word_pma(cross_line_pma, Word::new(CdrCode::Next, DataType::Fixnum, 0x55667788)));
    assert!(fb.dirty_lines[0], "Line 0 must be dirty");
    assert!(fb.dirty_lines[1], "Line 1 must be dirty");
    assert_eq!(fb.dirty_lines.iter().filter(|&&d| d).count(), 2);
    // Both bytes 158 and 161 are within Page 0 (0..1023)
    assert!(fb.dirty_pages.is_dirty(0));
    assert_eq!(fb.dirty_pages.count_dirty(), 1);
}

// ============================================================================
// 5. Console SLB: Queue Saturation, Overrun & High-Churn Wraparound
// ============================================================================

#[test]
fn test_c1_slb_queue_saturation_overrun_and_fifo_integrity() {
    let capacity = 32;
    let mut slb = ConsoleSlbQueue::new(capacity);

    assert_eq!(slb.capacity(), capacity);
    assert_eq!(slb.len(), 0);
    assert!(slb.is_empty());
    assert!(!slb.is_full());
    assert!(!slb.overrun);
    assert_eq!(slb.meter_bad_bytes, 0);

    // Fill exactly to capacity
    for i in 0..capacity {
        let pkt = 0x4000 | (i as u16);
        assert!(slb.push_packet(pkt), "Push {} within capacity must succeed", i);
    }
    assert_eq!(slb.len(), capacity);
    assert!(slb.is_full());
    assert!(!slb.overrun);
    assert_eq!(slb.meter_bad_bytes, 0);

    // Overrun: push 200 excess packets
    for i in 0..200 {
        let excess_pkt = 0x5000 | (i as u16);
        assert!(
            !slb.push_packet(excess_pkt),
            "Excess push {} must be rejected",
            i
        );
        assert!(slb.overrun, "Overrun flag must remain set");
    }
    assert_eq!(slb.len(), capacity, "Queue length must not grow beyond capacity");
    assert_eq!(slb.meter_bad_bytes, 200, "Bad bytes meter must record all 200 dropped packets");

    // Pop all packets and verify strict FIFO ordering of original 32 packets
    for i in 0..capacity {
        let expected = 0x4000 | (i as u16);
        let popped = slb.pop_packet();
        assert_eq!(
            popped,
            Some(expected),
            "Popped packet {} must match FIFO order",
            i
        );
    }

    // Now empty
    assert!(slb.is_empty());
    assert_eq!(slb.pop_packet(), None);
    assert_eq!(slb.read_word().data(), 0);

    // Overrun flag cleared by clear()
    slb.clear();
    assert!(!slb.overrun);
    assert_eq!(slb.meter_bad_bytes, 200, "Cumulative meter preserved across clear");
}

#[test]
fn test_c1_slb_high_churn_ring_buffer_wraparound() {
    let mut slb = ConsoleSlbQueue::new(8);

    // Run 10,000 push/pop cycles to stress circular wraparound in VecDeque
    let mut push_val: u16 = 0;
    let mut pop_val: u16 = 0;

    for _ in 0..10_000 {
        // Push 4 packets
        for _ in 0..4 {
            assert!(slb.push_packet(push_val));
            push_val = push_val.wrapping_add(1);
        }
        // Pop 4 packets
        for _ in 0..4 {
            let popped = slb.pop_packet().expect("must pop value");
            assert_eq!(popped, pop_val);
            pop_val = pop_val.wrapping_add(1);
        }
    }
    assert!(slb.is_empty());
    assert!(!slb.overrun);
    assert_eq!(slb.meter_bad_bytes, 0);
}

// ============================================================================
// 6. Console SLB: 88 Symbolics Scan Codes Bijectivity & Shift Keys Sweep
// ============================================================================

#[test]
fn test_c1_slb_88_scancode_bijectivity_and_shift_key_audit() {
    use symbolics_scan_code::*;

    // Comprehensive list of all 88 Symbolics scan codes
    let all_keys: [(&str, u8); 88] = [
        // Row 0: Function Keys (10 keys)
        ("FUNCTION", FUNCTION),
        ("ESCAPE", ESCAPE),
        ("REFRESH", REFRESH),
        ("SQUARE", SQUARE),
        ("CIRCLE", CIRCLE),
        ("TRIANGLE", TRIANGLE),
        ("CLEAR_INPUT", CLEAR_INPUT),
        ("SUSPEND", SUSPEND),
        ("RESUME", RESUME),
        ("ABORT", ABORT),
        // Row 1: Number Row (18 keys)
        ("NETWORK", NETWORK),
        ("COLON", COLON),
        ("KEY_1", KEY_1),
        ("KEY_2", KEY_2),
        ("KEY_3", KEY_3),
        ("KEY_4", KEY_4),
        ("KEY_5", KEY_5),
        ("KEY_6", KEY_6),
        ("KEY_7", KEY_7),
        ("KEY_8", KEY_8),
        ("KEY_9", KEY_9),
        ("KEY_0", KEY_0),
        ("MINUS", MINUS),
        ("EQUAL", EQUAL),
        ("BACKQUOTE", BACKQUOTE),
        ("BACKSLASH", BACKSLASH),
        ("BAR", BAR),
        ("HELP", HELP),
        // Row 2: QWERTY Upper Row (17 keys)
        ("LOCAL", LOCAL),
        ("TAB", TAB),
        ("KEY_Q", KEY_Q),
        ("KEY_W", KEY_W),
        ("KEY_E", KEY_E),
        ("KEY_R", KEY_R),
        ("KEY_T", KEY_T),
        ("KEY_Y", KEY_Y),
        ("KEY_U", KEY_U),
        ("KEY_I", KEY_I),
        ("KEY_O", KEY_O),
        ("KEY_P", KEY_P),
        ("LBRACKET", LBRACKET),
        ("RBRACKET", RBRACKET),
        ("BACKSPACE", BACKSPACE),
        ("PAGE", PAGE),
        ("COMPLETE", COMPLETE),
        // Row 3: Home Row (16 keys)
        ("SELECT", SELECT),
        ("RUB_OUT", RUB_OUT),
        ("KEY_A", KEY_A),
        ("KEY_S", KEY_S),
        ("KEY_D", KEY_D),
        ("KEY_F", KEY_F),
        ("KEY_G", KEY_G),
        ("KEY_H", KEY_H),
        ("KEY_J", KEY_J),
        ("KEY_K", KEY_K),
        ("KEY_L", KEY_L),
        ("SEMICOLON", SEMICOLON),
        ("QUOTE", QUOTE),
        ("RETURN", RETURN),
        ("LINE", LINE),
        ("END", END),
        // Row 4: Lower Row (17 keys)
        ("CAPS_LOCK", CAPS_LOCK),
        ("LEFT_SYMBOL", LEFT_SYMBOL),
        ("LEFT_SHIFT", LEFT_SHIFT),
        ("KEY_Z", KEY_Z),
        ("KEY_X", KEY_X),
        ("KEY_C", KEY_C),
        ("KEY_V", KEY_V),
        ("KEY_B", KEY_B),
        ("KEY_N", KEY_N),
        ("KEY_M", KEY_M),
        ("COMMA", COMMA),
        ("PERIOD", PERIOD),
        ("SLASH", SLASH),
        ("RIGHT_SHIFT", RIGHT_SHIFT),
        ("RIGHT_SYMBOL", RIGHT_SYMBOL),
        ("REPEAT", REPEAT),
        ("MODE_LOCK", MODE_LOCK),
        // Row 5: Modifier & Space Row (10 keys)
        ("LEFT_HYPER", LEFT_HYPER),
        ("LEFT_SUPER", LEFT_SUPER),
        ("LEFT_META", LEFT_META),
        ("LEFT_CONTROL", LEFT_CONTROL),
        ("SPACE", SPACE),
        ("RIGHT_CONTROL", RIGHT_CONTROL),
        ("RIGHT_META", RIGHT_META),
        ("RIGHT_SUPER", RIGHT_SUPER),
        ("RIGHT_HYPER", RIGHT_HYPER),
        ("SCROLL", SCROLL),
    ];

    // 1. Bijectivity Check: exactly 88 unique codes mapping to 0..=87 contiguously
    assert_eq!(all_keys.len(), 88);
    let mut seen = HashSet::new();
    for (name, code) in &all_keys {
        assert!(
            *code <= 87,
            "Key {} scan code {} exceeds maximum 87 (#o127)",
            name,
            code
        );
        assert!(
            seen.insert(*code),
            "Duplicate scan code {} for key {}",
            code,
            name
        );
    }
    assert_eq!(seen.len(), 88);
    for expected in 0..=87u8 {
        assert!(
            seen.contains(&expected),
            "Missing scan code {} in Symbolics matrix",
            expected
        );
    }

    // 2. Shift and Modifier Key Set Verification
    let modifier_keys = [
        ("LEFT_SHIFT", LEFT_SHIFT),
        ("RIGHT_SHIFT", RIGHT_SHIFT),
        ("CAPS_LOCK", CAPS_LOCK),
        ("MODE_LOCK", MODE_LOCK),
        ("LEFT_CONTROL", LEFT_CONTROL),
        ("RIGHT_CONTROL", RIGHT_CONTROL),
        ("LEFT_META", LEFT_META),
        ("RIGHT_META", RIGHT_META),
        ("LEFT_SUPER", LEFT_SUPER),
        ("RIGHT_SUPER", RIGHT_SUPER),
        ("LEFT_HYPER", LEFT_HYPER),
        ("RIGHT_HYPER", RIGHT_HYPER),
        ("LEFT_SYMBOL", LEFT_SYMBOL),
        ("RIGHT_SYMBOL", RIGHT_SYMBOL),
        ("REPEAT", REPEAT),
        ("SCROLL", SCROLL),
    ];

    for (name, code) in &modifier_keys {
        assert!(
            seen.contains(code),
            "Modifier key {} ({}) must belong to scan code set",
            name,
            code
        );
    }

    // 3. Packet Encoding Bijectivity (Key Down & Key Up)
    let mut encoded_packets = HashSet::new();
    for (_name, code) in &all_keys {
        let down_pkt = slb_packet::TYPE_KEY_DOWN | (*code as u16);
        let up_pkt = slb_packet::TYPE_KEY_UP | (*code as u16);

        // Check decoding
        assert_eq!((down_pkt >> 12) & 0xF, 0x4);
        assert_eq!((down_pkt & 0xFF) as u8, *code);
        assert_eq!((up_pkt >> 12) & 0xF, 0x5);
        assert_eq!((up_pkt & 0xFF) as u8, *code);

        assert!(encoded_packets.insert(down_pkt));
        assert!(encoded_packets.insert(up_pkt));
    }
    // 88 down + 88 up = 176 unique packets
    assert_eq!(encoded_packets.len(), 176);
}

// ============================================================================
// 7. Hawley Mouse: Bit Reversal Rotation Across All 8 Patterns (#o73516240)
// ============================================================================

#[test]
fn test_c1_slb_hawley_mouse_bit_reversal_truth_table_and_rotation() {
    // Exact truth table for 3-bit reversal:
    // Pattern (Binary) | Int | Reversed Binary | Reversed Int | Magic Shifted
    // 000              | 0   | 000             | 0            | (0o73516240 >> 0) & 7 = 0
    // 001              | 1   | 100             | 4            | (0o73516240 >> 3) & 7 = 4
    // 010              | 2   | 010             | 2            | (0o73516240 >> 6) & 7 = 2
    // 011              | 3   | 110             | 6            | (0o73516240 >> 9) & 7 = 6
    // 100              | 4   | 001             | 1            | (0o73516240 >> 12) & 7 = 1
    // 101              | 5   | 101             | 5            | (0o73516240 >> 15) & 7 = 5
    // 110              | 6   | 011             | 3            | (0o73516240 >> 18) & 7 = 3
    // 111              | 7   | 111             | 7            | (0o73516240 >> 21) & 7 = 7
    let expected_table: [(u8, u8); 8] = [
        (0b000, 0b000), // 0 -> 0
        (0b001, 0b100), // 1 -> 4
        (0b010, 0b010), // 2 -> 2
        (0b011, 0b110), // 3 -> 6
        (0b100, 0b001), // 4 -> 1
        (0b101, 0b101), // 5 -> 5
        (0b110, 0b011), // 6 -> 3
        (0b111, 0b111), // 7 -> 7
    ];

    assert_eq!(HawleyMouseTracker::REVERSAL_MAGIC, 0o73516240);
    assert_eq!(HawleyMouseTracker::REVERSAL_MAGIC, 0x00EE_9CA0);

    for &(input, expected_rev) in &expected_table {
        let rev_bitwise = HawleyMouseTracker::reverse_3bits(input);
        let rev_rot = HawleyMouseTracker::reverse_3bits_rot(input);

        assert_eq!(
            rev_bitwise, expected_rev,
            "Bitwise reverse failed for pattern {:03b}",
            input
        );
        assert_eq!(
            rev_rot, expected_rev,
            "Rotation lookup failed for pattern {:03b}",
            input
        );
        assert_eq!(
            rev_bitwise, rev_rot,
            "Bitwise and rotation lookup must produce identical results for pattern {:03b}",
            input
        );

        // Involution property: (x^R)^R = x
        assert_eq!(
            HawleyMouseTracker::reverse_3bits(rev_bitwise),
            input,
            "Involution failed for pattern {:03b}",
            input
        );
    }

    // Extended sweep across all 256 u8 values:
    // High bits (>2) must not affect low 3-bit reversal
    let tracker = HawleyMouseTracker::default();
    for byte in 0..=255u8 {
        let expected = expected_table[(byte & 0x07) as usize].1;
        assert_eq!(
            HawleyMouseTracker::reverse_3bits(byte),
            expected,
            "Byte 0x{:02X} bitwise reversal failed",
            byte
        );
        assert_eq!(
            HawleyMouseTracker::reverse_3bits_rot(byte),
            expected,
            "Byte 0x{:02X} rotation reversal failed",
            byte
        );

        // Packet encode/decode roundtrip
        let pkt = tracker.encode_switch_packet(byte);
        let decoded = HawleyMouseTracker::decode_mouse_switch_packet(pkt);
        assert_eq!(
            decoded,
            byte & 0x07,
            "Packet roundtrip failed for byte 0x{:02X}",
            byte
        );
    }
}

#[test]
fn test_c1_slb_hawley_mouse_micro_motion_vector_sweep() {
    // Sweep full range of dx, dy motion signums
    let test_deltas: [i8; 7] = [-128, -50, -1, 0, 1, 50, 127];

    for &dx in &test_deltas {
        for &dy in &test_deltas {
            let pkt = HawleyMouseTracker::encode_move_packet(dx, dy);

            // Packet type must strictly be TYPE_MOUSE_MOVE (0x1000)
            assert_eq!(pkt & 0xF000, slb_packet::TYPE_MOUSE_MOVE);

            let x_code = match dx.signum() {
                0 => 0u16,
                1 => 1u16,
                -1 => 2u16,
                _ => unreachable!(),
            };
            let y_code = match dy.signum() {
                0 => 0u16,
                1 => 1u16,
                -1 => 2u16,
                _ => unreachable!(),
            };
            let expected_cmd = (x_code << 2) | y_code;
            let actual_cmd = (pkt >> 8) & 0x0F;
            assert_eq!(
                actual_cmd, expected_cmd,
                "Motion packet command mismatch for dx={}, dy={}",
                dx, dy
            );
        }
    }
}
