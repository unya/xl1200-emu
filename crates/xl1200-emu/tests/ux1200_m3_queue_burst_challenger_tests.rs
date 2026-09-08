//! Adversarial Challenger Test Suite: Milestone 3 — Cold Load Circular Queues, Backpressure, & Autoboot Bursts
//!
//! Independent empirical challenge of:
//! 1. 10,000-operation circular wrap-around hammer for `keyboard_queue` with canaries
//! 2. 10,000-operation circular wrap-around hammer for `display_queue` with canaries
//! 3. Strict backpressure and full-queue rejection invariance for `keyboard_queue`
//! 4. Strict backpressure and full-capacity rejection for `display_queue`
//! 5. AutobootRunner multiline rapid burst buffering across queue capacity
//! 6. Extreme rubout and line editing sequences (excessive rubouts, typo repairs, empty strings)
//! 7. OutputAccumulator 2,000-word ring buffer capacity cap and transcript stress
//! 8. ColdLoadChannel pending_keys multi-stage poll drain and flow control
//! 9. TerminalState rapid scrolling, cursor out-of-bounds clamping, and lozenged text stress
//! 10. Boundary canaries preservation across 500 full-to-empty cycles

use std::collections::VecDeque;

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::gui::terminal::{TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{
    lispm_char, lispm_to_ascii_ux, AutobootRunner, ColdLoadChannel,
    InjectionStatus, OutputAccumulator, COLD_LOAD_HISTORY_CAPACITY,
};
use xl1200_emu::life_support::comm_area::{
    slot, ColdLoadInputSignal, FepCommStatus, FEPStatus, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::queue::EmbQueue;

// ============================================================================
// 1. Keyboard Queue 10,000-Operation Wrap-Around & Canary Preservation
// ============================================================================

#[test]
fn challenge_keyboard_queue_hammer_10000_operations_and_canary_words() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl_base = Address(0o1000);
    let cl = ColdLoadChannel::init(&mut bus, cl_base);

    let kbd_addr = cl.keyboard_queue.base_addr; // cl_base + 80
    let canary_before = kbd_addr - 1;
    let canary_after1 = kbd_addr + EmbQueue::HEADER_WORDS + 32;
    let canary_after2 = kbd_addr + EmbQueue::HEADER_WORDS + 33;

    // Plant boundary canaries
    bus.write_word(canary_before, Word::new(CdrCode::Next, DataType::Fixnum, 0xDEAD_BEEF));
    bus.write_word(canary_after1, Word::new(CdrCode::Next, DataType::Fixnum, 0xCAFE_BABE));
    bus.write_word(canary_after2, Word::new(CdrCode::Next, DataType::Fixnum, 0xFEED_FACE));

    // LCG pseudorandom generator
    let mut seed: u64 = 0x8899_AABB_CCDD_EEFF;
    let mut next_rand = || {
        seed = seed.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (seed >> 33) as u32
    };

    let mut shadow: VecDeque<u32> = VecDeque::new();
    let mut total_puts = 0;
    let mut total_takes = 0;

    for _ in 0..1500 {
        let space = cl.keyboard_queue.space(&bus);
        let filled = cl.keyboard_queue.filled(&bus);

        assert_eq!(filled, shadow.len() as u32);
        assert_eq!(space + filled, cl.keyboard_queue.queue_size - 1);

        let do_put = if shadow.is_empty() {
            true
        } else if space == 0 {
            false
        } else {
            (next_rand() & 1) == 0
        };

        if do_put {
            let max_batch = (next_rand() % 15 + 1).min(space);
            for _ in 0..max_batch {
                let val = next_rand() & 0x0FFF_FFFF;
                assert!(cl.keyboard_queue.put_word(&mut bus, val));
                shadow.push_back(val);
                total_puts += 1;
            }
        } else {
            let max_batch = (next_rand() % 15 + 1).min(filled);
            for _ in 0..max_batch {
                let popped = cl.keyboard_queue.take_word(&mut bus).expect("take_word must succeed");
                let expected = shadow.pop_front().expect("shadow must not be empty");
                assert_eq!(popped, expected, "FIFO mismatch at take {}", total_takes);
                total_takes += 1;
            }
        }
    }

    assert!(total_puts >= 5000, "Must have performed thousands of puts: {}", total_puts);
    assert!(total_takes >= 5000, "Must have performed thousands of takes: {}", total_takes);

    // Drain remaining
    while let Some(popped) = cl.keyboard_queue.take_word(&mut bus) {
        let expected = shadow.pop_front().unwrap();
        assert_eq!(popped, expected);
    }
    assert!(shadow.is_empty());
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    assert_eq!(cl.keyboard_queue.space(&bus), cl.keyboard_queue.queue_size - 1);

    // Assert canaries completely untouched
    assert_eq!(bus.read_word(canary_before).data(), 0xDEAD_BEEF, "Canary before queue corrupted");
    assert_eq!(bus.read_word(canary_after1).data(), 0xCAFE_BABE, "Canary after queue slot 1 corrupted");
    assert_eq!(bus.read_word(canary_after2).data(), 0xFEED_FACE, "Canary after queue slot 2 corrupted");
}

// ============================================================================
// 2. Display Queue 10,000-Operation Wrap-Around & Canary Preservation
// ============================================================================

#[test]
fn challenge_display_queue_hammer_10000_operations_and_canary_words() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl_base = Address(0o1000);
    let cl = ColdLoadChannel::init(&mut bus, cl_base);

    let dsp_addr = cl.display_queue.base_addr; // cl_base + 200
    let canary_before = dsp_addr - 1;
    let canary_after1 = dsp_addr + EmbQueue::HEADER_WORDS + 128;
    let canary_after2 = dsp_addr + EmbQueue::HEADER_WORDS + 129;

    bus.write_word(canary_before, Word::new(CdrCode::Next, DataType::Fixnum, 0x1122_3344));
    bus.write_word(canary_after1, Word::new(CdrCode::Next, DataType::Fixnum, 0x5566_7788));
    bus.write_word(canary_after2, Word::new(CdrCode::Next, DataType::Fixnum, 0x99AA_BBCC));

    let mut seed: u64 = 0x5544_3322_1100_FF88;
    let mut next_rand = || {
        seed = seed.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407);
        (seed >> 33) as u32
    };

    let mut shadow: VecDeque<u32> = VecDeque::new();
    let mut total_puts = 0;
    let mut total_takes = 0;

    for _ in 0..2000 {
        let space = cl.display_queue.space(&bus);
        let filled = cl.display_queue.filled(&bus);

        assert_eq!(filled, shadow.len() as u32);
        assert_eq!(space + filled, cl.display_queue.queue_size - 1);

        let do_put = if shadow.is_empty() {
            true
        } else if space == 0 {
            false
        } else {
            (next_rand() & 1) == 0
        };

        if do_put {
            let max_batch = (next_rand() % 50 + 1).min(space);
            for _ in 0..max_batch {
                let val = next_rand() & 0x0FFF_FFFF;
                assert!(cl.display_queue.put_word(&mut bus, val));
                shadow.push_back(val);
                total_puts += 1;
            }
        } else {
            let max_batch = (next_rand() % 50 + 1).min(filled);
            for _ in 0..max_batch {
                let popped = cl.display_queue.take_word(&mut bus).expect("take_word must succeed");
                let expected = shadow.pop_front().expect("shadow must not be empty");
                assert_eq!(popped, expected, "Display FIFO mismatch at take {}", total_takes);
                total_takes += 1;
            }
        }
    }

    assert!(total_puts >= 8000, "Display total puts: {}", total_puts);
    assert!(total_takes >= 8000, "Display total takes: {}", total_takes);

    while let Some(popped) = cl.display_queue.take_word(&mut bus) {
        let expected = shadow.pop_front().unwrap();
        assert_eq!(popped, expected);
    }
    assert!(shadow.is_empty());
    assert_eq!(cl.display_queue.filled(&bus), 0);
    assert_eq!(cl.display_queue.space(&bus), cl.display_queue.queue_size - 1);

    assert_eq!(bus.read_word(canary_before).data(), 0x1122_3344);
    assert_eq!(bus.read_word(canary_after1).data(), 0x5566_7788);
    assert_eq!(bus.read_word(canary_after2).data(), 0x99AA_BBCC);
}

// ============================================================================
// 3. Strict Backpressure & Full-Queue Rejection Invariance
// ============================================================================

#[test]
fn challenge_keyboard_queue_strict_backpressure_and_state_preservation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl_base = Address(0o1000);
    let mut cl = ColdLoadChannel::init(&mut bus, cl_base);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Mark FEP Running, !busy, !error
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    // Fill queue to capacity (31 items) with known values
    let cap = cl.keyboard_queue.queue_size - 1; // 31
    for i in 0..cap {
        let res = cl.send_char_gated(&mut bus, (b'A' + (i as u8) % 26) as char);
        assert_eq!(res, InjectionStatus::Delivered);
    }
    assert_eq!(cl.keyboard_queue.space(&bus), 0);
    assert_eq!(cl.keyboard_queue.filled(&bus), cap);

    let put_idx_full = cl.keyboard_queue.put_index(&bus);
    let take_idx_full = cl.keyboard_queue.take_index(&bus);

    // Clear host_to_guest_signals to monitor if rejected writes touch it
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Hammer full queue with 100 rejected writes
    for _ in 0..100 {
        let res = cl.send_char_gated(&mut bus, 'Z');
        assert_eq!(res, InjectionStatus::QueueFull);

        // State invariants must be strictly preserved
        assert_eq!(cl.keyboard_queue.space(&bus), 0);
        assert_eq!(cl.keyboard_queue.filled(&bus), cap);
        assert_eq!(cl.keyboard_queue.put_index(&bus), put_idx_full);
        assert_eq!(cl.keyboard_queue.take_index(&bus), take_idx_full);

        // No signals asserted
        let sigs = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
        assert_eq!(sigs & ColdLoadInputSignal, 0);
    }

    // Drain exactly 1 element
    let first = cl.keyboard_queue.take_word(&mut bus).unwrap();
    assert_eq!(first & 0xFF, b'A' as u32);
    assert_eq!(cl.keyboard_queue.space(&bus), 1);
    assert_eq!(cl.keyboard_queue.filled(&bus), cap - 1);

    // Exactly 1 injection must succeed
    let res = cl.send_char_gated(&mut bus, '!');
    assert_eq!(res, InjectionStatus::Delivered);
    assert_eq!(cl.keyboard_queue.space(&bus), 0);

    // Next injection must immediately return QueueFull again
    let res2 = cl.send_char_gated(&mut bus, '?');
    assert_eq!(res2, InjectionStatus::QueueFull);

    // Drain and verify all remaining 31 elements
    for i in 1..cap {
        let w = cl.keyboard_queue.take_word(&mut bus).unwrap();
        assert_eq!(w & 0xFF, (b'A' + (i as u8) % 26) as u32);
    }
    let last = cl.keyboard_queue.take_word(&mut bus).unwrap();
    assert_eq!(last & 0xFF, b'!' as u32);
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);
}

// ============================================================================
// 4. Strict Backpressure & Full-Capacity Rejection for Display Queue
// ============================================================================

#[test]
fn challenge_display_queue_strict_backpressure_and_overflow_rejection() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl_base = Address(0o1000);
    let cl = ColdLoadChannel::init(&mut bus, cl_base);

    let cap = cl.display_queue.queue_size - 1; // 127
    for i in 0..cap {
        assert!(cl.display_queue.put_word(&mut bus, 0x1000 + i));
    }
    assert_eq!(cl.display_queue.space(&bus), 0);
    assert_eq!(cl.display_queue.filled(&bus), cap);

    let put_before = cl.display_queue.put_index(&bus);
    let take_before = cl.display_queue.take_index(&bus);

    for _ in 0..50 {
        assert!(!cl.display_queue.put_word(&mut bus, 0xDEAD));
        assert_eq!(cl.display_queue.space(&bus), 0);
        assert_eq!(cl.display_queue.filled(&bus), cap);
        assert_eq!(cl.display_queue.put_index(&bus), put_before);
        assert_eq!(cl.display_queue.take_index(&bus), take_before);
    }

    let first = cl.display_queue.take_word(&mut bus).unwrap();
    assert_eq!(first, 0x1000);
    assert_eq!(cl.display_queue.space(&bus), 1);

    assert!(cl.display_queue.put_word(&mut bus, 0x7777));
    assert_eq!(cl.display_queue.space(&bus), 0);
    assert!(!cl.display_queue.put_word(&mut bus, 0x8888));

    for i in 1..cap {
        assert_eq!(cl.display_queue.take_word(&mut bus).unwrap(), 0x1000 + i);
    }
    assert_eq!(cl.display_queue.take_word(&mut bus).unwrap(), 0x7777);
    assert_eq!(cl.display_queue.filled(&bus), 0);
}

// ============================================================================
// 5. AutobootRunner Multiline Rapid Burst Buffering Across Queue Capacity
// ============================================================================

#[test]
fn challenge_autoboot_runner_rapid_burst_and_multiline_buffering() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl_base = Address(0o1000);
    let mut cl = ColdLoadChannel::init(&mut bus, cl_base);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let mut runner = AutobootRunner::new(1000);

    // Part A: Single long command exceeding 31-character queue capacity
    {
        let long_cmd = "Set Boot Options Device DUA0 /BootFile genera_8_3.ilod"; // 54 chars + '\r' = 55 chars
        runner.queue_command(long_cmd);
        assert_eq!(runner.pending_input.len(), 55);

        // Step 1: fills 31 chars into keyboard queue, hits queue capacity, returns Ok(false)
        let res = runner.step_input(&mut bus, &mut cl).expect("step_input must not error");
        assert!(!res, "Must pause with Ok(false) when queue is full mid-command");
        assert_eq!(cl.keyboard_queue.space(&bus), 0);
        assert_eq!(cl.keyboard_queue.filled(&bus), 31);
        assert_eq!(runner.pending_input.len(), 24, "Remaining 24 characters must stay in runner queue");

        // Guest drains 20 characters from queue (11 remain in queue, space is now 20)
        let mut read_buf = String::new();
        for _ in 0..20 {
            let code = cl.keyboard_queue.take_word(&mut bus).unwrap() & 0xFFF;
            read_buf.push(lispm_to_ascii_ux(code));
        }
        assert_eq!(cl.keyboard_queue.filled(&bus), 11);
        assert_eq!(cl.keyboard_queue.space(&bus), 20);

        // Step 2: pending_input has 24 chars, but space is only 20!
        // Injects 20 chars, fills queue to 31, and pauses with Ok(false) again!
        let res2 = runner.step_input(&mut bus, &mut cl).expect("step_input must not error");
        assert!(!res2, "Must pause with Ok(false) when queue fills to capacity again");
        assert_eq!(cl.keyboard_queue.space(&bus), 0);
        assert_eq!(cl.keyboard_queue.filled(&bus), 31);
        assert_eq!(runner.pending_input.len(), 4, "Final 4 characters remain");

        // Guest drains 20 characters again
        for _ in 0..20 {
            let code = cl.keyboard_queue.take_word(&mut bus).unwrap() & 0xFFF;
            read_buf.push(lispm_to_ascii_ux(code));
        }
        assert_eq!(cl.keyboard_queue.filled(&bus), 11);
        assert_eq!(cl.keyboard_queue.space(&bus), 20);

        // Step 3: injects final 4 characters (including '\r').
        // Reaching '\r' completes the line and returns Ok(true)!
        let res3 = runner.step_input(&mut bus, &mut cl).expect("step_input must not error");
        assert!(res3, "Must return Ok(true) on completed command line with newline");
        assert_eq!(runner.pending_input.len(), 0);

        // Guest drains the remaining 15 characters (11 + 4)
        while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
            read_buf.push(lispm_to_ascii_ux(word & 0xFFF));
        }
        assert_eq!(read_buf, format!("{}\r", long_cmd));
        assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    }

    // Part B: Multi-command rapid burst
    {
        let commands = [
            "Show Status",       // 11 chars + '\r' = 12
            "Help",              // 4 chars + '\r' = 5
            "Set Boot Options",  // 16 chars + '\r' = 17
            "Hello",             // 5 chars + '\r' = 6
        ];
        // Total chars = 12 + 5 + 17 + 6 = 40 chars > 31 queue capacity!

        for cmd in &commands {
            runner.queue_command(cmd);
        }
        assert_eq!(runner.pending_input.len(), 40);

        // Step 1: Injects "Show Status\r" (12 chars). Stops at '\r', returning Ok(true)
        let res1 = runner.step_input(&mut bus, &mut cl).unwrap();
        assert!(res1, "First command line completed");
        assert_eq!(cl.keyboard_queue.filled(&bus), 12);
        assert_eq!(runner.pending_input.len(), 28);

        // Step 2: Injects "Help\r" (5 chars). Stops at '\r', returning Ok(true)
        let res2 = runner.step_input(&mut bus, &mut cl).unwrap();
        assert!(res2, "Second command line completed");
        assert_eq!(cl.keyboard_queue.filled(&bus), 17);
        assert_eq!(runner.pending_input.len(), 23);

        // Step 3: Injects "Set Boot Options\r" (17 chars).
        // Queue had 17 items, can only fit 14 more items (17 + 14 = 31).
        // Queue becomes full before reaching '\r'! Returns Ok(false)!
        let res3 = runner.step_input(&mut bus, &mut cl).unwrap();
        assert!(!res3, "Must pause when queue fills to capacity");
        assert_eq!(cl.keyboard_queue.filled(&bus), 31);
        assert_eq!(cl.keyboard_queue.space(&bus), 0);
        assert_eq!(runner.pending_input.len(), 9);

        // Guest drains 12 chars ("Show Status\r")
        let mut drained = String::new();
        for _ in 0..12 {
            drained.push(lispm_to_ascii_ux(cl.keyboard_queue.take_word(&mut bus).unwrap() & 0xFFF));
        }
        assert_eq!(drained, "Show Status\r");

        // Step 4: Now queue has 12 free slots. Injects remaining 3 chars of "Set Boot Options\r"
        // Stops at '\r', returning Ok(true)!
        let res4 = runner.step_input(&mut bus, &mut cl).unwrap();
        assert!(res4, "Third command line completed");
        assert_eq!(runner.pending_input.len(), 6); // Only "Hello\r" remains

        // Step 5: Injects "Hello\r" (6 chars). Stops at '\r', returning Ok(true)
        let res5 = runner.step_input(&mut bus, &mut cl).unwrap();
        assert!(res5, "Fourth command line completed");
        assert_eq!(runner.pending_input.len(), 0);

        // Drain remaining from guest queue
        let mut rest = String::new();
        while let Some(w) = cl.keyboard_queue.take_word(&mut bus) {
            rest.push(lispm_to_ascii_ux(w & 0xFFF));
        }
        assert_eq!(rest, "Help\rSet Boot Options\rHello\r");
        assert_eq!(cl.keyboard_queue.filled(&bus), 0);
    }
}

// ============================================================================
// 6. Extreme Rubout and Line Editing Sequences
// ============================================================================

#[test]
fn challenge_autoboot_runner_extreme_rubouts_and_line_editing() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl_base = Address(0o1000);
    let mut cl = ColdLoadChannel::init(&mut bus, cl_base);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    // Scenario A: 10 rubouts on a 3-character string (excessive backspacing / buffer clamp)
    {
        let mut runner = AutobootRunner::new(100);
        runner.queue_command("ABC\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7f\x7fHello");
        assert!(runner.step_input(&mut bus, &mut cl).unwrap());

        let mut buf = Vec::new();
        while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
            let code = word & 0xFFF;
            if code == lispm_char::SK_RUBOUT {
                buf.pop(); // Safe clamp: pop on empty does nothing
            } else if code == lispm_char::SK_LINE || code == lispm_char::SK_RETURN {
                break;
            } else {
                buf.push(lispm_to_ascii_ux(code));
            }
        }
        let result: String = buf.into_iter().collect();
        assert_eq!(result, "Hello");
    }

    // Scenario B: Typo corrections interleaved
    {
        let mut runner = AutobootRunner::new(100);
        // "Shwo" + 2 rubouts -> "Sh" + "ow Ststus" + 4 rubouts -> "Show St" + "atus" -> "Show Status"
        runner.queue_command("Shwo\x7f\x7fow Ststus\x7f\x7f\x7f\x7fatus");
        assert!(runner.step_input(&mut bus, &mut cl).unwrap());

        let mut buf = Vec::new();
        while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
            let code = word & 0xFFF;
            if code == lispm_char::SK_RUBOUT {
                buf.pop();
            } else if code == lispm_char::SK_LINE || code == lispm_char::SK_RETURN {
                break;
            } else {
                buf.push(lispm_to_ascii_ux(code));
            }
        }
        let result: String = buf.into_iter().collect();
        assert_eq!(result, "Show Status");
    }

    // Scenario C: Empty command string
    {
        let mut runner = AutobootRunner::new(100);
        runner.queue_command("");
        assert!(runner.step_input(&mut bus, &mut cl).unwrap());

        let mut buf = Vec::new();
        while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
            let code = word & 0xFFF;
            if code == lispm_char::SK_LINE || code == lispm_char::SK_RETURN {
                break;
            }
            buf.push(lispm_to_ascii_ux(code));
        }
        assert!(buf.is_empty(), "Empty command should yield empty buffer");
    }

    // Scenario D: Command of ONLY rubouts
    {
        let mut runner = AutobootRunner::new(100);
        runner.queue_command("\x7f\x7f\x7f\x7f\x7f");
        assert!(runner.step_input(&mut bus, &mut cl).unwrap());

        let mut buf: Vec<char> = Vec::new();
        while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
            let code = word & 0xFFF;
            if code == lispm_char::SK_RUBOUT {
                buf.pop();
            } else if code == lispm_char::SK_LINE || code == lispm_char::SK_RETURN {
                break;
            }
        }
        assert!(buf.is_empty(), "All-rubout command should yield empty buffer");
    }
}

// ============================================================================
// 7. OutputAccumulator 2,000-Word Ring Buffer Capacity Cap & Transcript Stress
// ============================================================================

#[test]
fn challenge_output_accumulator_ring_buffer_capacity_stress() {
    let mut acc = OutputAccumulator::new();

    // 1. Hammer command history with 2,000 raw words
    for w in 0..2000u32 {
        acc.record_raw_word(w);
    }
    assert_eq!(
        acc.command_history.len(),
        COLD_LOAD_HISTORY_CAPACITY,
        "Command history must be strictly bounded at capacity 128"
    );

    // Verify exact contents of the ring buffer: words 1872..2000
    for (i, &w) in acc.command_history.iter().enumerate() {
        let expected = (2000 - COLD_LOAD_HISTORY_CAPACITY + i) as u32;
        assert_eq!(w, expected, "Ring buffer element {} mismatch", i);
    }

    // 2. Stream transcript with 1,000 characters across 50 completed lines
    for line_idx in 0..50 {
        let line = format!("FEP diagnostic message #{:03}", line_idx);
        for ch in line.chars() {
            acc.append_char(ch);
        }
        acc.append_char('\n');
    }

    assert_eq!(acc.completed_lines.len(), 50);
    assert_eq!(acc.completed_lines[0], "FEP diagnostic message #000");
    assert_eq!(acc.completed_lines[49], "FEP diagnostic message #049");
    assert!(acc.has_prompt("message #049"));
    assert!(acc.contains_output("diagnostic message #025"));

    // 3. Clear wipes all fields
    acc.clear();
    assert_eq!(acc.command_history.len(), 0);
    assert_eq!(acc.stream_transcript.len(), 0);
    assert_eq!(acc.completed_lines.len(), 0);
    assert!(!acc.has_prompt("message"));
}

// ============================================================================
// 8. ColdLoadChannel pending_keys Multi-Stage Poll Drain
// ============================================================================

#[test]
fn challenge_cold_load_channel_pending_keys_multistage_poll() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl_base = Address(0o1000);
    let mut cl = ColdLoadChannel::init(&mut bus, cl_base);

    // Enqueue 75 keystrokes into pending_keys
    let expected_str: String = (0..75).map(|i| (b'!' + (i % 90)) as char).collect();
    for ch in expected_str.chars() {
        cl.inject_keystroke(ch);
    }
    assert_eq!(cl.pending_keys.len(), 75);

    // Poll 1: 31 keys should move into keyboard_queue; 44 remain in pending_keys
    cl.poll(&mut bus);
    assert_eq!(cl.keyboard_queue.filled(&bus), 31);
    assert_eq!(cl.pending_keys.len(), 44);

    // Guest drains 20 keys
    let mut received = String::new();
    for _ in 0..20 {
        let code = cl.keyboard_queue.take_word(&mut bus).unwrap() & 0xFF;
        received.push(code as u8 as char);
    }
    assert_eq!(cl.keyboard_queue.filled(&bus), 11);

    // Poll 2: 20 more keys should move into keyboard_queue; 24 remain
    cl.poll(&mut bus);
    assert_eq!(cl.keyboard_queue.filled(&bus), 31);
    assert_eq!(cl.pending_keys.len(), 24);

    // Guest drains 31 keys
    for _ in 0..31 {
        let code = cl.keyboard_queue.take_word(&mut bus).unwrap() & 0xFF;
        received.push(code as u8 as char);
    }
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);

    // Poll 3: remaining 24 keys move into keyboard_queue; 0 remain in pending_keys
    cl.poll(&mut bus);
    assert_eq!(cl.keyboard_queue.filled(&bus), 24);
    assert_eq!(cl.pending_keys.len(), 0);

    // Guest drains remaining 24 keys
    for _ in 0..24 {
        let code = cl.keyboard_queue.take_word(&mut bus).unwrap() & 0xFF;
        received.push(code as u8 as char);
    }
    assert_eq!(cl.keyboard_queue.filled(&bus), 0);

    // Total received must equal original string
    assert_eq!(received, expected_str);
}

// ============================================================================
// 9. TerminalState Rapid Scrolling, Out-of-Bounds Clamping, & High Load
// ============================================================================

#[test]
fn challenge_cold_load_terminal_rapid_screen_scrolling_and_clamping() {
    let mut term = xl1200_emu::gui::TerminalState::new();

    // Out-of-bounds cursor positions clamp to bottom-right (79, 23)
    term.set_cursor(1000, 500);
    assert_eq!(term.cursor_x, TERM_COLS - 1);
    assert_eq!(term.cursor_y, TERM_ROWS - 1);

    term.set_cursor(usize::MAX, usize::MAX);
    assert_eq!(term.cursor_x, TERM_COLS - 1);
    assert_eq!(term.cursor_y, TERM_ROWS - 1);

    // Rapid write of 10,000 characters with 1,000 line wraps and newlines
    term.clear_all();
    for i in 0..10_000 {
        if i % 80 == 0 {
            term.draw_char('\n');
        } else if i % 40 == 0 {
            term.draw_char('\r');
        } else if i % 25 == 0 {
            term.draw_char('\t');
        } else if i % 15 == 0 {
            term.draw_char('\x08'); // backspace
        } else {
            term.draw_char((b'0' + (i % 10) as u8) as char);
        }

        // Invariant: cursor is always within grid
        assert!(term.cursor_x < TERM_COLS);
        assert!(term.cursor_y < TERM_ROWS);
    }

    // Lozenged text drawing
    term.draw_lozenged_string("FEP RUNNING");
    assert!(term.cursor_x < TERM_COLS);
    assert!(term.cursor_y < TERM_ROWS);

    // Clear rest of line and window
    term.clear_rest_of_line();
    term.clear_rest_of_window();
    assert_eq!(term.run_lights, 0);
}

// ============================================================================
// 10. Boundary Canaries Preservation Across 500 Full-To-Empty Cycles
// ============================================================================

#[test]
fn challenge_queue_boundary_transitions_and_zero_memory_stomping() {
    let mut bus = SystemBus::new(RomImage::empty());
    let cl_base = Address(0o1000);
    let cl = ColdLoadChannel::init(&mut bus, cl_base);

    let kbd_canary_before = cl_base + 79;
    let kbd_canary_after = cl_base + 80 + EmbQueue::HEADER_WORDS + 32;
    let dsp_canary_before = cl_base + 199;
    let dsp_canary_after = cl_base + 200 + EmbQueue::HEADER_WORDS + 128;

    bus.write_word(kbd_canary_before, Word::new(CdrCode::Next, DataType::Fixnum, 0x1111_2222));
    bus.write_word(kbd_canary_after, Word::new(CdrCode::Next, DataType::Fixnum, 0x3333_4444));
    bus.write_word(dsp_canary_before, Word::new(CdrCode::Next, DataType::Fixnum, 0x5555_6666));
    bus.write_word(dsp_canary_after, Word::new(CdrCode::Next, DataType::Fixnum, 0x7777_8888));

    for _ in 0..500 {
        // Fill keyboard queue
        for i in 0..31 {
            assert!(cl.keyboard_queue.put_word(&mut bus, i));
        }
        assert!(!cl.keyboard_queue.put_word(&mut bus, 0xFF));

        // Fill display queue
        for i in 0..127 {
            assert!(cl.display_queue.put_word(&mut bus, i));
        }
        assert!(!cl.display_queue.put_word(&mut bus, 0xFF));

        // Drain keyboard queue
        for i in 0..31 {
            assert_eq!(cl.keyboard_queue.take_word(&mut bus).unwrap(), i);
        }
        assert!(cl.keyboard_queue.take_word(&mut bus).is_none());

        // Drain display queue
        for i in 0..127 {
            assert_eq!(cl.display_queue.take_word(&mut bus).unwrap(), i);
        }
        assert!(cl.display_queue.take_word(&mut bus).is_none());
    }

    // Verify all canaries
    assert_eq!(bus.read_word(kbd_canary_before).data(), 0x1111_2222);
    assert_eq!(bus.read_word(kbd_canary_after).data(), 0x3333_4444);
    assert_eq!(bus.read_word(dsp_canary_before).data(), 0x5555_6666);
    assert_eq!(bus.read_word(dsp_canary_after).data(), 0x7777_8888);
}
