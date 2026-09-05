//! Integration & unit tests for the Symbolics 128-bit shift register keyboard matrix
//! and modern keymap translation based on `hanshuebner/symbolics-keyboard`.

use xl1200_emu::hw::{
    slb_packet, symbolics_scan_code, ConsoleSlbQueue, HostKey, SymbolicsKeyMapper,
    SymbolicsKeyboardMatrix, KEYBOARD_MATRIX_BYTES,
};

#[test]
fn test_symbolics_keyboard_shift_register_basic() {
    let mut matrix = SymbolicsKeyboardMatrix::new();

    // Verify initial idle state: all switches open (high)
    for code in 0..128 {
        assert!(!matrix.is_pressed(code), "Key {code} should be idle initially");
    }

    // Press key SELECT (0o010 = 8)
    matrix.set_key_state(symbolics_scan_code::SELECT, true);
    assert!(matrix.is_pressed(symbolics_scan_code::SELECT));

    // Shift register simulation:
    // Pulse CLR to reset pointer
    matrix.pulse_clear();

    // Bits 0..7 should be idle
    for bit in 0..8 {
        assert!(!matrix.read_din_active(), "Bit {bit} should be idle");
        assert_eq!(matrix.read_din_raw_level(), 1, "DIN logic level should be high (idle)");
        matrix.pulse_clock();
    }

    // Bit 8 (SELECT) should be active
    assert!(matrix.read_din_active(), "Bit 8 (SELECT) should be active");
    assert_eq!(matrix.read_din_raw_level(), 0, "DIN logic level should be low (pressed)");
    matrix.pulse_clock();

    // Bit 9 should be idle again
    assert!(!matrix.read_din_active(), "Bit 9 should be idle");

    // Release key
    matrix.set_key_state(symbolics_scan_code::SELECT, false);
    assert!(!matrix.is_pressed(symbolics_scan_code::SELECT));
}

#[test]
fn test_symbolics_keyboard_poll_bytes() {
    let mut matrix = SymbolicsKeyboardMatrix::new();

    // Press SELECT (bit 8 = byte 1, bit 0)
    matrix.set_key_state(symbolics_scan_code::SELECT, true);

    let bytes = matrix.poll_keyboard_bytes();
    assert_eq!(bytes.len(), KEYBOARD_MATRIX_BYTES);

    // In Hans Huebner's `poll_keyboard()`, byte 1 bit 0 is shifted into MSB first:
    // When bit 8 is pressed, byte 1 has bit 0 active
    assert_eq!(bytes[0], 0x00, "Byte 0 should have no pressed keys");
    assert_ne!(bytes[1], 0x00, "Byte 1 should reflect pressed SELECT key");
}

#[test]
fn test_symbolics_keyboard_latching_switches() {
    let mut matrix = SymbolicsKeyboardMatrix::new();

    assert!(!matrix.caps_lock);
    assert!(!matrix.mode_lock);

    matrix.set_caps_lock(true);
    assert!(matrix.caps_lock);
    assert!(matrix.is_pressed(symbolics_scan_code::CAPS_LOCK));

    matrix.set_mode_lock(true);
    assert!(matrix.mode_lock);
    assert!(matrix.is_pressed(symbolics_scan_code::MODE_LOCK));

    // `all_keys_up()` preserves mechanical latching switches
    matrix.set_key_state(symbolics_scan_code::KEY_A, true);
    assert!(matrix.is_pressed(symbolics_scan_code::KEY_A));

    matrix.all_keys_up();
    assert!(!matrix.is_pressed(symbolics_scan_code::KEY_A));
    assert!(matrix.caps_lock, "Caps lock should remain latched after all_keys_up");
    assert!(matrix.mode_lock, "Mode lock should remain latched after all_keys_up");
}

#[test]
fn test_symbolics_keymap_coverage() {
    use symbolics_scan_code::*;

    // Function keys mapping to Symbolics system commands
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F1), Some(SELECT));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F2), Some(NETWORK));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F3), Some(FUNCTION));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F4), Some(SUSPEND));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F5), Some(RESUME));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F6), Some(ABORT));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F7), Some(LEFT_SUPER));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F8), Some(LEFT_HYPER));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F9), Some(SCROLL));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F10), Some(CLEAR_INPUT));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F11), Some(COMPLETE));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::F12), Some(HELP));

    // Modifiers
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::LeftCtrl), Some(LEFT_CONTROL));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::RightCtrl), Some(RIGHT_CONTROL));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::LeftAlt), Some(LEFT_META));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::RightAlt), Some(RIGHT_META));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::LeftSuper), Some(LOCAL));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::RightSuper), Some(RIGHT_SUPER));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Menu), Some(RIGHT_HYPER));

    // Keypad Symbolics shapes & Lisp keys
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Kp0), Some(REFRESH));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Kp1), Some(END));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Kp2), Some(TRIANGLE));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Kp3), Some(CIRCLE));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Kp4), Some(SQUARE));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Kp5), Some(RIGHT_SYMBOL));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Kp6), Some(PAGE));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Kp7), Some(LINE));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Kp8), Some(LEFT_SYMBOL));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::KpMinus), Some(BAR));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::KpMultiply), Some(COLON));

    // Editing
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Delete), Some(RUB_OUT));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Backspace), Some(BACKSPACE));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Space), Some(SPACE));
    assert_eq!(SymbolicsKeyMapper::host_key_to_symbolics(HostKey::Return), Some(RETURN));
}

#[test]
fn test_keyboard_to_slb_packet_flow() {
    let mut queue = ConsoleSlbQueue::new(64);
    let mut matrix = SymbolicsKeyboardMatrix::new();

    // Press Key A
    assert!(SymbolicsKeyMapper::process_key_down(HostKey::A, &mut queue, &mut matrix));
    assert!(matrix.is_pressed(symbolics_scan_code::KEY_A));
    assert_eq!(queue.len(), 1);

    let pkt = queue.pop_packet().expect("packet expected");
    assert_eq!(pkt & 0xF000, slb_packet::TYPE_KEY_DOWN);
    assert_eq!((pkt & 0x00FF) as u8, symbolics_scan_code::KEY_A);

    // Release Key A
    assert!(SymbolicsKeyMapper::process_key_up(HostKey::A, &mut queue, &mut matrix));
    assert!(!matrix.is_pressed(symbolics_scan_code::KEY_A));
    assert_eq!(queue.len(), 1);

    let pkt = queue.pop_packet().expect("packet expected");
    assert_eq!(pkt & 0xF000, slb_packet::TYPE_KEY_UP);
    assert_eq!((pkt & 0x00FF) as u8, symbolics_scan_code::KEY_A);

    // All keys up
    matrix.set_key_state(symbolics_scan_code::SELECT, true);
    SymbolicsKeyMapper::process_all_keys_up(&mut queue, &mut matrix);
    assert!(!matrix.is_pressed(symbolics_scan_code::SELECT));

    let pkt = queue.pop_packet().expect("packet expected");
    assert_eq!(pkt, slb_packet::TYPE_ALL_KEYS_UP);
}

#[test]
fn test_ascii_character_mapping() {
    use symbolics_scan_code::*;

    // Lowercase 'a' -> KEY_A, shift=false
    assert_eq!(SymbolicsKeyMapper::ascii_to_symbolics('a'), Some((KEY_A, false)));

    // Uppercase 'A' -> KEY_A, shift=true
    assert_eq!(SymbolicsKeyMapper::ascii_to_symbolics('A'), Some((KEY_A, true)));

    // Number '1' -> KEY_1, shift=false
    assert_eq!(SymbolicsKeyMapper::ascii_to_symbolics('1'), Some((KEY_1, false)));

    // '!' -> KEY_1, shift=true
    assert_eq!(SymbolicsKeyMapper::ascii_to_symbolics('!'), Some((KEY_1, true)));

    // Return -> RETURN, shift=false
    assert_eq!(SymbolicsKeyMapper::ascii_to_symbolics('\r'), Some((RETURN, false)));

    // Rubout (0x7F) -> RUB_OUT
    assert_eq!(SymbolicsKeyMapper::ascii_to_symbolics('\x7F'), Some((RUB_OUT, false)));
}
