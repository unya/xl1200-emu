//! Milestone 3 Integration Tests: Dual Physical Console & Serial UART Subsystems.
//!
//! Comprehensive tests verifying:
//! 1. Physical 1280x1024 1-bit Monochrome Framebuffer (PMA 0x00880000..=0x008A7FFF),
//!    geometry, scanline stride, bit order, dual dirty tracking, Netpbm P4 export.
//! 2. Synchronous Line Board (SLB) Console Port (PMA 0x00880020), 16-bit packet protocol,
//!    88-key Symbolics scan code matrix bijectivity, Hawley mouse tracker (#o73516240 bit reversal).
//! 3. Zilog Z8530 SCC Dual-Channel UART (PMA 0x00880200..=0x00880203), WR0-WR15, RR0-RR15,
//!    baud rate generator (TC=14 for 9600 8N1 at 4.9152 MHz), SerialBackend trait.
//! 4. Domino Intel 8032 Microcontroller & NXP1000 Headless Serial Console, 2-position Debug Switch,
//!    ASCII Ctrl-_ escape sequence translator, sticky modifiers, calendar clock, reset register.
//! 5. Motherboard Bus Interconnect: peripheral precedence over framebuffer, Zone 31 VMA=PMA transparency.

use std::collections::HashSet;
use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::hw::*;

// ============================================================================
// 1. Framebuffer Subsystem Tests
// ============================================================================

#[test]
fn test_m3_framebuffer_pma_bounds_and_dimensions() {
    assert_eq!(FB_BASE_ADDR, 0x0088_0000);
    assert_eq!(FB_END_ADDR, 0x008A_7FFF);
    assert_eq!(FB_WIDTH, 1280);
    assert_eq!(FB_HEIGHT, 1024);
    assert_eq!(FB_STRIDE_WORDS, 40);
    assert_eq!(FB_STRIDE_BYTES, 160);
    assert_eq!(FB_TOTAL_WORDS, 40_960);
    assert_eq!(FB_TOTAL_BYTES, 163_840);
    assert_eq!(FB_PAGE_COUNT, 160);

    assert!(MerlinFramebuffer::contains_pma(FB_BASE_ADDR));
    assert!(MerlinFramebuffer::contains_pma(FB_END_ADDR));
    assert!(MerlinFramebuffer::contains_pma(0x0089_0000));
    assert!(!MerlinFramebuffer::contains_pma(FB_BASE_ADDR - 1));
    assert!(!MerlinFramebuffer::contains_pma(FB_END_ADDR + 1));
}

#[test]
fn test_m3_framebuffer_pixel_set_get_and_raster_endianness() {
    let mut fb = MerlinFramebuffer::new();

    // Initially white (all 0s)
    assert!(!fb.get_pixel(0, 0));
    assert!(!fb.get_pixel(1279, 1023));

    // Bit 7 leftmost (x=0), Bit 0 rightmost (x=7) within each byte
    fb.set_pixel(0, 0, true);
    assert!(fb.get_pixel(0, 0));
    assert_eq!(fb.memory[0] & 0x80, 0x80);
    assert_eq!(fb.memory[0] & 0x7F, 0x00);

    fb.set_pixel(7, 0, true);
    assert!(fb.get_pixel(7, 0));
    assert_eq!(fb.memory[0] & 0x01, 0x01);

    // Clear pixel 0
    fb.set_pixel(0, 0, false);
    assert!(!fb.get_pixel(0, 0));
    assert_eq!(fb.memory[0] & 0x80, 0x00);
    assert_eq!(fb.memory[0] & 0x01, 0x01); // pixel 7 remains set

    // Word writing in big-endian byte sequence matching memory[0] = 0xAA for 0xAAAAAAAA
    let word = Word::new(CdrCode::Next, DataType::Fixnum, 0xAA55_F00F);
    assert!(fb.write_word_pma(FB_BASE_ADDR, word));
    assert_eq!(fb.memory[0], 0xAA);
    assert_eq!(fb.memory[1], 0x55);
    assert_eq!(fb.memory[2], 0xF0);
    assert_eq!(fb.memory[3], 0x0F);

    // Read back tagged word
    let read_back = fb.read_word(FB_BASE_ADDR).expect("read word");
    assert_eq!(read_back.tag(), DataType::Fixnum);
    assert_eq!(read_back.cdr(), CdrCode::Next);
    assert_eq!(read_back.data(), 0xAA55_F00F);
}

#[test]
fn test_m3_framebuffer_dual_dirty_tracking() {
    let mut fb = MerlinFramebuffer::new();

    assert!(!fb.dirty_lines[0]);
    assert!(!fb.dirty_pages.any_dirty());
    assert_eq!(fb.dirty_pages.count_dirty(), 0);

    // Write to line 50 (page 50 * 160 / 1024 = 8000 / 1024 = 7)
    fb.set_pixel(10, 50, true);
    assert!(fb.dirty_lines[50]);
    assert!(!fb.dirty_lines[49]);
    assert!(!fb.dirty_lines[51]);
    assert!(fb.dirty_pages.is_dirty(7));
    assert!(!fb.dirty_pages.is_dirty(6));
    assert!(!fb.dirty_pages.is_dirty(8));
    assert_eq!(fb.dirty_pages.count_dirty(), 1);

    // Write to exact end of framebuffer (page 159, line 1023)
    let end_pma = FB_END_ADDR - 3;
    assert!(fb.write_word_pma(end_pma, Word::new(CdrCode::Next, DataType::Fixnum, 0x12345678)));
    assert!(fb.dirty_lines[1023]);
    assert!(fb.dirty_pages.is_dirty(159));
    assert_eq!(fb.dirty_pages.count_dirty(), 2);

    // Clear dirty flags
    fb.clear_dirty();
    assert!(!fb.dirty_lines[50]);
    assert!(!fb.dirty_lines[1023]);
    assert!(!fb.dirty_pages.any_dirty());
    assert_eq!(fb.dirty_pages.count_dirty(), 0);
}

#[test]
fn test_m3_framebuffer_polarity_and_rgba_render() {
    let mut fb = MerlinFramebuffer::new();

    // Default BlackOnWhite: 0 = White (0xFFFFFFFF), 1 = Black (0x000000FF)
    assert_eq!(fb.polarity, DisplayPolarity::BlackOnWhite);
    assert_eq!(fb.pixel_to_rgba(false), 0xFFFF_FFFF);
    assert_eq!(fb.pixel_to_rgba(true), 0x0000_00FF);

    // Invert to WhiteOnBlack: 0 = Black (0x000000FF), 1 = White (0xFFFFFFFF)
    fb.polarity = DisplayPolarity::WhiteOnBlack;
    assert_eq!(fb.pixel_to_rgba(false), 0x0000_00FF);
    assert_eq!(fb.pixel_to_rgba(true), 0xFFFF_FFFF);

    // Render full RGBA buffer
    fb.polarity = DisplayPolarity::BlackOnWhite;
    fb.set_pixel(0, 0, true);
    let mut rgba = vec![0u32; FB_WIDTH * FB_HEIGHT];
    fb.render_rgba(&mut rgba);
    assert_eq!(rgba[0], 0x0000_00FF); // Black pixel at (0, 0)
    assert_eq!(rgba[1], 0xFFFF_FFFF); // White pixel at (1, 0)
}

#[test]
fn test_m3_framebuffer_netpbm_p4_export() {
    let mut fb = MerlinFramebuffer::new();
    fb.set_pixel(0, 0, true);
    fb.set_pixel(1279, 1023, true);

    let pbm = fb.dump_pbm();
    let expected_header = "P4\n1280 1024\n";
    assert!(pbm.starts_with(expected_header.as_bytes()));
    assert_eq!(pbm.len(), expected_header.len() + FB_TOTAL_BYTES);

    let payload = &pbm[expected_header.len()..];
    assert_eq!(payload[0] & 0x80, 0x80);
    assert_eq!(payload[FB_TOTAL_BYTES - 1] & 0x01, 0x01);
}

// ============================================================================
// 2. SLB Console & Keyboard Subsystem Tests
// ============================================================================

#[test]
fn test_m3_slb_packet_types_canonical_and_compat() {
    assert_eq!(slb_packet::TYPE_MOUSE_SWITCH, 0x0000);
    assert_eq!(slb_packet::TYPE_MOUSE_MOVE, 0x1000);
    assert_eq!(slb_packet::TYPE_ALL_KEYS_UP, 0x2000);
    assert_eq!(slb_packet::TYPE_STATUS, 0x3000);
    assert_eq!(slb_packet::TYPE_KEY_DOWN, 0x4000);
    assert_eq!(slb_packet::TYPE_KEY_UP, 0x5000);
    assert_eq!(slb_packet::TYPE_SERIAL_WINDOW, 0x6000);
    assert_eq!(slb_packet::TYPE_SERIAL_IN, 0x7000);

    // Compatibility aliases
    assert_eq!(slb_packet::LEGACY_TYPE_MOUSE_MOVE, 0x2000);
    assert_eq!(slb_packet::LEGACY_TYPE_MOUSE_SWITCH, 0x3000);
}

#[test]
fn test_m3_slb_88_key_scan_code_matrix_bijectivity() {
    use symbolics_scan_code::*;

    let all_codes: [u8; 88] = [
        // Row 0 (10 keys)
        FUNCTION, ESCAPE, REFRESH, SQUARE, CIRCLE, TRIANGLE, CLEAR_INPUT, SUSPEND, RESUME, ABORT,
        // Row 1 (18 keys)
        NETWORK, COLON, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0,
        MINUS, EQUAL, BACKQUOTE, BACKSLASH, BAR, HELP,
        // Row 2 (17 keys)
        LOCAL, TAB, KEY_Q, KEY_W, KEY_E, KEY_R, KEY_T, KEY_Y, KEY_U, KEY_I, KEY_O, KEY_P,
        LBRACKET, RBRACKET, BACKSPACE, PAGE, COMPLETE,
        // Row 3 (16 keys)
        SELECT, RUB_OUT, KEY_A, KEY_S, KEY_D, KEY_F, KEY_G, KEY_H, KEY_J, KEY_K, KEY_L,
        SEMICOLON, QUOTE, RETURN, LINE, END,
        // Row 4 (17 keys)
        CAPS_LOCK, LEFT_SYMBOL, LEFT_SHIFT, KEY_Z, KEY_X, KEY_C, KEY_V, KEY_B, KEY_N, KEY_M,
        COMMA, PERIOD, SLASH, RIGHT_SHIFT, RIGHT_SYMBOL, REPEAT, MODE_LOCK,
        // Row 5 (10 keys)
        LEFT_HYPER, LEFT_SUPER, LEFT_META, LEFT_CONTROL, SPACE, RIGHT_CONTROL, RIGHT_META,
        RIGHT_SUPER, RIGHT_HYPER, SCROLL,
    ];

    let mut set = HashSet::new();
    for &code in &all_codes {
        assert!(code <= 87, "Scan code {} exceeds maximum 87 (#o127)", code);
        assert!(set.insert(code), "Duplicate scan code found: {} (#o{:03o})", code, code);
    }

    // Must have exactly 88 keys covering 0..=87 contiguously
    assert_eq!(set.len(), 88);
    for i in 0..=87u8 {
        assert!(set.contains(&i), "Missing scan code in matrix: {} (#o{:03o})", i, i);
    }
}

#[test]
fn test_m3_slb_key_event_packet_encoding_and_fifo_order() {
    let mut slb = ConsoleSlbQueue::new(16);

    assert!(slb.is_empty());
    assert_eq!(slb.len(), 0);

    // Enqueue keys
    assert!(slb.enqueue_key_down(symbolics_scan_code::SPACE));
    assert!(slb.enqueue_key_up(symbolics_scan_code::SPACE));
    assert!(slb.enqueue_key_down(symbolics_scan_code::ABORT));
    assert!(slb.enqueue_all_keys_up());

    assert_eq!(slb.len(), 4);

    // FIFO pops
    assert_eq!(slb.pop_packet(), Some(0x4000 | (symbolics_scan_code::SPACE as u16)));
    assert_eq!(slb.pop_packet(), Some(0x5000 | (symbolics_scan_code::SPACE as u16)));
    assert_eq!(slb.pop_packet(), Some(0x4000 | (symbolics_scan_code::ABORT as u16)));
    assert_eq!(slb.pop_packet(), Some(slb_packet::TYPE_ALL_KEYS_UP));
    assert_eq!(slb.pop_packet(), None);
}

#[test]
fn test_m3_slb_hawley_mouse_bit_reversal_parity() {
    // Mathematical proof parity test: reverse_3bits vs reverse_3bits_rot (#o73516240)
    for raw in 0..=7u8 {
        let rev1 = HawleyMouseTracker::reverse_3bits(raw);
        let rev2 = HawleyMouseTracker::reverse_3bits_rot(raw);
        assert_eq!(rev1, rev2, "Mismatch for raw button value {}", raw);

        // Involution property: reverse of reverse is identity
        assert_eq!(HawleyMouseTracker::reverse_3bits(rev1), raw);
    }

    let tracker = HawleyMouseTracker::default();

    // Button 1 (Left): bit 0 -> reversed bit 2 (4) -> sub-cmd 4
    let pkt = tracker.encode_switch_packet(1);
    assert_eq!(pkt & 0xF000, slb_packet::TYPE_MOUSE_SWITCH);
    assert_eq!(HawleyMouseTracker::decode_mouse_switch_packet(pkt), 1);

    // Button 2 (Middle): bit 1 -> reversed bit 1 (2) -> sub-cmd 2
    let pkt = tracker.encode_switch_packet(2);
    assert_eq!(HawleyMouseTracker::decode_mouse_switch_packet(pkt), 2);

    // Button 4 (Right): bit 2 -> reversed bit 0 (1) -> sub-cmd 1
    let pkt = tracker.encode_switch_packet(4);
    assert_eq!(HawleyMouseTracker::decode_mouse_switch_packet(pkt), 4);

    // Micro-motion packets: dx=+1, dy=-1
    let move_pkt = HawleyMouseTracker::encode_move_packet(1, -1);
    assert_eq!(move_pkt & 0xF000, slb_packet::TYPE_MOUSE_MOVE);
    // x_code = 1, y_code = 2 -> cmd = (1 << 2) | 2 = 6 -> (6 << 8) = 0x0600
    assert_eq!((move_pkt >> 8) & 0x0F, 0x06);
}

#[test]
fn test_m3_slb_queue_capacity_overrun_and_bad_bytes_metering() {
    let mut slb = ConsoleSlbQueue::new(3);

    assert!(slb.enqueue_key_down(1));
    assert!(slb.enqueue_key_down(2));
    assert!(slb.enqueue_key_down(3));
    assert!(slb.is_full());
    assert!(!slb.overrun);
    assert_eq!(slb.meter_bad_bytes, 0);

    // Overrun rejected
    assert!(!slb.enqueue_key_down(4));
    assert!(slb.overrun);
    assert_eq!(slb.meter_bad_bytes, 1);

    assert_eq!(slb.pop_packet(), Some(0x4001));
    assert_eq!(slb.pop_packet(), Some(0x4002));
    assert_eq!(slb.pop_packet(), Some(0x4003));
    assert_eq!(slb.pop_packet(), None);

    // Clear flushes overrun
    slb.clear();
    assert!(!slb.overrun);
    assert!(slb.is_empty());
}

// ============================================================================
// 3. Z8530 SCC UART Subsystem Tests
// ============================================================================

#[test]
fn test_m3_z8530_baud_rate_generator_formula_and_defaults() {
    // 9600 Baud at 4.9152 MHz, mode x16: TC = (4915200 / (2 * 9600 * 16)) - 2 = 16 - 2 = 14
    let tc = Z8530Uart::calculate_baud_time_constant(
        Z8530_DEFAULT_CLOCK_HZ,
        Z8530_DEFAULT_BAUD,
        Z8530_DEFAULT_CLOCK_MODE,
    );
    assert_eq!(tc, Some(14));
    assert_eq!(tc.unwrap(), Z8530_DEFAULT_TIME_CONSTANT);

    // Error cases
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 0, 16), None);
    assert_eq!(Z8530Uart::calculate_baud_time_constant(4_915_200, 9600, 0), None);
    assert_eq!(Z8530Uart::calculate_baud_time_constant(100, 9600, 16), None);
}

#[test]
fn test_m3_z8530_register_bank_wr_and_rr() {
    let mut uart = Z8530Uart::new();

    // Initial RR0: Tx Buffer Empty (bit 2), CTS (bit 5), DCD (bit 3)
    let status = uart.read_status();
    assert_ne!(status & rr0::TX_BUFFER_EMPTY, 0);
    assert_ne!(status & rr0::CTS, 0);
    assert_ne!(status & rr0::DCD, 0);
    assert_eq!(status & rr0::RX_CHAR_AVAILABLE, 0);

    // Write time constant to WR12/WR13: TC = 14 (0x000E)
    // Select WR12: Command 1 (Point High) + reg 4 = WR12
    uart.write_control(wr0::CMD_POINT_HIGH | 4);
    uart.write_control(0x0E);
    // Select WR13: Command 1 (Point High) + reg 5 = WR13
    uart.write_control(wr0::CMD_POINT_HIGH | 5);
    uart.write_control(0x00);

    assert_eq!(uart.channel_a.wr[12], 0x0E);
    assert_eq!(uart.channel_a.wr[13], 0x00);
}

#[test]
fn test_m3_z8530_polled_transmission_and_reception_lifecycle() {
    let mut uart = Z8530Uart::new();

    // Transmit 'F', 'E', 'P', '>'
    uart.write_data(b'F');
    uart.write_data(b'E');
    uart.write_data(b'P');
    uart.write_data(b'>');

    assert_eq!(uart.tx_buffer, b"FEP>");

    // Push into RX FIFO
    uart.rx_fifo.push(b'H');
    uart.rx_fifo.push(b'i');

    let status = uart.read_status();
    assert_ne!(status & rr0::RX_CHAR_AVAILABLE, 0);

    assert_eq!(uart.read_data(), Some(b'H'));
    assert_eq!(uart.read_data(), Some(b'i'));
    assert_eq!(uart.read_data(), None);

    let status_after = uart.read_status();
    assert_eq!(status_after & rr0::RX_CHAR_AVAILABLE, 0);
}

#[test]
fn test_m3_z8530_serial_backend_memory_and_null() {
    let mut channel = Z8530Channel::new();
    let backend = Box::new(MemorySerialBackend::new());
    channel.set_backend(backend);

    // Transmit
    channel.write_data(b'A');
    channel.write_data(b'B');

    assert_eq!(channel.tx_buffer, b"AB");

    // Re-attach backend to inspect
    let mut mem = MemorySerialBackend::new();
    mem.inject_input(b"CMD\n");
    channel.set_backend(Box::new(mem));

    assert_eq!(channel.read_data(), Some(b'C'));
    assert_eq!(channel.read_data(), Some(b'M'));
    assert_eq!(channel.read_data(), Some(b'D'));
    assert_eq!(channel.read_data(), Some(b'\n'));
    assert_eq!(channel.read_data(), None);

    // Null backend
    channel.set_backend(Box::new(NullSerialBackend));
    channel.write_data(b'Z');
    assert_eq!(channel.read_data(), None);
}

#[test]
fn test_m3_z8530_dual_channel_independence() {
    let mut uart = Z8530Uart::new();

    // Channel A: Console
    uart.write_channel_data(0, b'A');
    // Channel B: Bulkhead
    uart.write_channel_data(1, b'B');

    assert_eq!(uart.channel_a.tx_buffer, b"A");
    assert_eq!(uart.channel_b.tx_buffer, b"B");

    uart.channel_a.rx_fifo.push(b'1');
    uart.channel_b.rx_fifo.push(b'2');

    assert_eq!(uart.read_channel_data(0), Some(b'1'));
    assert_eq!(uart.read_channel_data(1), Some(b'2'));
}

// ============================================================================
// 4. Domino Intel 8032 & NXP1000 Headless Console Tests
// ============================================================================

#[test]
fn test_m3_domino_debug_switch_modes() {
    let mut domino = Domino8032Controller::new();
    assert_eq!(domino.console.debug_switch, DebugSwitchPosition::Normal);

    domino.console.debug_switch = DebugSwitchPosition::Debug;
    assert_eq!(domino.console.debug_switch, DebugSwitchPosition::Debug);
}

#[test]
fn test_m3_domino_ctrl_underscore_escape_translation() {
    let mut console = Nxp1000SerialConsole::new();

    // Helper macro to feed escape sequence
    let feed_esc = |con: &mut Nxp1000SerialConsole, c: u8| -> Option<u8> {
        let first = con.feed_char(CTRL_UNDERSCORE);
        assert_eq!(first, None, "Ctrl-_ prefix must activate escape and return None");
        assert!(con.escape_active);
        con.feed_char(c)
    };

    // Authoritative escape table assertions
    assert_eq!(feed_esc(&mut console, b'a'), Some(symbolics_key::ABORT));
    assert_eq!(feed_esc(&mut console, b'A'), Some(symbolics_key::ABORT));
    assert_eq!(feed_esc(&mut console, b'b'), Some(symbolics_key::BREAK));
    assert_eq!(feed_esc(&mut console, b'c'), Some(symbolics_key::COMPLETE));
    assert_eq!(feed_esc(&mut console, b'e'), Some(symbolics_key::END));
    assert_eq!(feed_esc(&mut console, b'f'), Some(symbolics_key::FUNCTION));
    assert_eq!(feed_esc(&mut console, b'r'), Some(symbolics_key::REFRESH));
    assert_eq!(feed_esc(&mut console, b'h'), Some(0x3F)); // '?'
    assert_eq!(feed_esc(&mut console, b'i'), Some(symbolics_key::CLEAR_INPUT));
    assert_eq!(feed_esc(&mut console, b'l'), Some(symbolics_key::LINE));
    assert_eq!(feed_esc(&mut console, b'n'), Some(symbolics_key::NETWORK));
    assert_eq!(feed_esc(&mut console, b'p'), Some(symbolics_key::PAGE));
    assert_eq!(feed_esc(&mut console, b'u'), Some(symbolics_key::RESUME));
    assert_eq!(feed_esc(&mut console, b's'), Some(symbolics_key::SELECT));
    assert_eq!(feed_esc(&mut console, b'x'), Some(symbolics_key::ESCAPE));
    assert_eq!(feed_esc(&mut console, b'1'), Some(symbolics_key::SQUARE));
    assert_eq!(feed_esc(&mut console, b'2'), Some(symbolics_key::CIRCLE));
    assert_eq!(feed_esc(&mut console, b'3'), Some(symbolics_key::TRIANGLE));
    assert_eq!(feed_esc(&mut console, b'0'), Some(0x00));
    assert_eq!(feed_esc(&mut console, b' '), Some(symbolics_key::SCROLL));

    // Double Ctrl-_ cancels escape and outputs literal 0x1F
    assert_eq!(feed_esc(&mut console, CTRL_UNDERSCORE), Some(CTRL_UNDERSCORE));
    assert!(!console.escape_active);

    // Normal ASCII passthrough
    assert_eq!(console.feed_char(b'Z'), Some(b'Z'));
}

#[test]
fn test_m3_domino_sticky_modifier_tracking() {
    let mut console = Nxp1000SerialConsole::new();

    assert!(!console.sticky_control);
    assert!(!console.sticky_meta);
    assert!(!console.sticky_shift);

    // Ctrl-^ toggles sticky Control
    assert_eq!(console.feed_char(CTRL_CARET), None);
    assert!(console.sticky_control);

    // Tagged character carries CONTROL modifier bit
    let tagged = console.feed_char_tagged(b'x').expect("tagged key");
    assert_eq!(tagged, (b'x' as u16) | modifier_mask::CONTROL);

    // Ctrl-[ toggles sticky Meta
    assert_eq!(console.feed_char(CTRL_LBRACKET), None);
    assert!(console.sticky_meta);

    // Both Control and Meta active
    let tagged2 = console.feed_char_tagged(b'c').expect("tagged key");
    assert_eq!(tagged2, (b'c' as u16) | modifier_mask::CONTROL | modifier_mask::META);

    // Toggle off Control
    assert_eq!(console.feed_char(CTRL_CARET), None);
    assert!(!console.sticky_control);

    let tagged3 = console.feed_char_tagged(b'y').expect("tagged key");
    assert_eq!(tagged3, (b'y' as u16) | modifier_mask::META);
}

#[test]
fn test_m3_domino_calendar_clock_and_reset_register() {
    let mut domino = Domino8032Controller::new();

    // Default calendar
    let (sec, min, hour, day, mon, yr, dow) = domino.read_calendar_clock();
    assert_eq!((sec, min, hour, day, mon, yr, dow), (0, 0, 12, 5, 9, 96, 4));

    // Set new calendar clock
    domino.set_calendar_clock(30, 45, 14, 25, 12, 97, 3);
    assert_eq!(domino.read_calendar_clock(), (30, 45, 14, 25, 12, 97, 3));

    // Reset register
    assert_eq!(domino.read_reset_register(), reset_reg_bits::CACHE_ENABLE);
    domino.write_reset_register(
        reset_reg_bits::CACHE_ENABLE | reset_reg_bits::HEARTBEAT_LED | reset_reg_bits::RUN_LIGHT,
    );
    assert_eq!(
        domino.read_reset_register(),
        reset_reg_bits::CACHE_ENABLE | reset_reg_bits::HEARTBEAT_LED | reset_reg_bits::RUN_LIGHT
    );
}

// ============================================================================
// 5. SystemBus & HardwareManager Interconnect Tests
// ============================================================================

#[test]
fn test_m3_bus_interconnect_peripheral_precedence_over_framebuffer() {
    let hw = HardwareManager::new();
    let mut bus = SystemBus::with_hardware(RomImage::empty(), hw);

    // SLB console port (0x00880020) vs Framebuffer:
    // Write packet to SLB queue via HardwareManager
    bus.hardware().unwrap().console_slb.borrow_mut().enqueue_key_down(0x42);
    let slb_word = bus.read_word(Address(SLB_PORT_ADDR));
    assert_eq!(slb_word.data(), 0x4042); // Popped SLB packet, NOT framebuffer data!

    // Z8530 UART Control port (0x00880200) vs Framebuffer:
    let uart_word = bus.read_word(Address(Z8530_CHA_CTL_ADDR));
    // Bit 2 (TX_BUFFER_EMPTY) must be set
    assert_ne!(uart_word.data() & (rr0::TX_BUFFER_EMPTY as u32), 0);

    // Framebuffer memory write at non-register location 0x00880100:
    let fb_word = Word::new(CdrCode::Next, DataType::Fixnum, 0xCAFEBABE);
    bus.write_word(Address(0x00880100), fb_word);
    let fb_read = bus.read_word(Address(0x00880100));
    assert_eq!(fb_read.data(), 0xCAFEBABE);
    assert!(bus.hardware().unwrap().framebuffer.borrow().dirty_lines[0x100 / FB_STRIDE_BYTES]);
}

#[test]
fn test_m3_bus_zone31_vma_to_pma_transparency() {
    let hw = HardwareManager::new();
    let mut bus = SystemBus::with_hardware(RomImage::empty(), hw);

    // Zone 31 VMA 0xF888_0000 normalizes to PMA 0x0088_0000
    let vma_fb = Address(0xF888_0000);
    assert_eq!(bus.normalize_pma(vma_fb), 0x0088_0000);

    let test_word = Word::new(CdrCode::Next, DataType::Fixnum, 0x1234_5678);
    bus.write_word(vma_fb, test_word);

    // Read back via Zone 31 VMA
    let read_vma = bus.read_word(vma_fb);
    assert_eq!(read_vma.data(), 0x1234_5678);

    // Read back directly from HardwareManager framebuffer PMA
    let read_fb = bus.hardware().unwrap().framebuffer.borrow().read_word(0x0088_0000).unwrap();
    assert_eq!(read_fb.data(), 0x1234_5678);

    // Zone 31 VMA for UART: 0xF888_0200 normalizes to 0x0088_0200
    let vma_uart = Address(0xF888_0200);
    assert_eq!(bus.normalize_pma(vma_uart), 0x0088_0200);
    let uart_word = bus.read_word(vma_uart);
    assert_ne!(uart_word.data() & (rr0::TX_BUFFER_EMPTY as u32), 0);
}

#[test]
fn test_m3_hardware_manager_reset_propagation() {
    let hw = HardwareManager::new();

    // Mutate state across subsystems
    hw.framebuffer.borrow_mut().set_pixel(100, 100, true);
    hw.console_slb.borrow_mut().enqueue_key_down(0x10);
    hw.uart.borrow_mut().write_data(b'X');
    hw.domino.borrow_mut().write_reset_register(0xDEADBEEF);

    assert!(hw.framebuffer.borrow().dirty_pages.any_dirty());
    assert!(!hw.console_slb.borrow().is_empty());
    assert!(!hw.uart.borrow().tx_buffer.is_empty());
    assert_eq!(hw.domino.borrow().read_reset_register(), 0xDEADBEEF);

    // Propagate hardware reset
    hw.reset();

    assert!(!hw.framebuffer.borrow().dirty_pages.any_dirty());
    assert!(hw.console_slb.borrow().is_empty());
    assert!(hw.uart.borrow().channel_a.rx_fifo.is_empty());
    assert_eq!(hw.domino.borrow().read_reset_register(), reset_reg_bits::CACHE_ENABLE);
}
