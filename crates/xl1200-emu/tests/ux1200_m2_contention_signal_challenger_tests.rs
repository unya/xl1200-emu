//! Empirical Challenger Stress Tests for Milestone 2:
//! UX1200 FEP Diagnostic & Status Probing Harness (Challenger 1)
//!
//! Stress-tests:
//! 1. Concurrent Contention across `share_0..3` Buffer:
//!    - Multi-threaded contention with authentic patterns (checkerboard, walking 1s/0s, all-ones, incrementing)
//!    - 4-thread high-concurrency contention
//!    - Direct multi-threaded contention on `SystemBus` memory
//! 2. Signal Synchronization & Race Conditions:
//!    - Simultaneous assertion of `ColdLoadInputSignal` and `ColdLoadOutputSignal`
//!    - Burst keystrokes with interleaved signal clearing and queue state validation
//!    - All 8 orthogonal signals asserted simultaneously across both directions
//!    - `WaitForEvent` race condition and unblocking semantics
//! 3. Reset Request Count Edge Cases:
//!    - `device_prom_reset_request_count` wrapping at `u32::MAX` and `i32::MAX`
//!    - Adjacent memory slot isolation (slots 194 and 196) during overflow
//!    - Complex interleaving of `BootReset`, `DevicePROMReset`, `AreYouThere`, `ReadNVRAM`, and `FEPReset`
//!    - Invalid and tampered reset request codes
//!    - Pulse mailbox rapid alternating stress

use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;

use ivory_core::address::Address;
use ivory_core::cpu::Pc;
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::life_support::comm_area::{
    self, slot, ColdLoadInputSignal, ColdLoadOutputSignal, CommandSignal, ConsoleInputSignal,
    ConsoleOutputSignal, DiskSignal, FEPStatus, GuestStatus, HostFileSignal, NetworkSignal,
    ResetRequest, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

// ============================================================================
// 1. Concurrent Contention across `share_0..3` Buffer
// ============================================================================

#[test]
fn challenge_contention_authentic_patterns_multi_threaded() {
    // Modeled directly on ContentionTest in test.c lines 971-1050:
    // Testing multiple pattern pairs to ensure 32-bit atomic word integrity without torn reads.
    let pattern_pairs = [
        // Pair 1: Checkerboard vs Inverse Checkerboard
        (
            [0x5555_5555u32, 0x5555_AAAAu32, 0xAAAA_5555u32, 0xAAAA_AAAAu32],
            [0x3333_3333u32, 0x3333_CCCCu32, 0xCCCC_3333u32, 0xCCCC_CCCCu32],
        ),
        // Pair 2: Walking 1s vs Walking 0s
        (
            [0x0001_0001u32, 0x0002_0002u32, 0x0004_0004u32, 0x0008_0008u32],
            [0xFFFE_FFFEu32, 0xFFFD_FFFDu32, 0xFFFB_FFFAu32, 0xFFF7_FFF6u32],
        ),
        // Pair 3: All-ones vs All-zeros
        (
            [0xFFFF_FFFFu32, 0xFFFF_FFFFu32, 0xFFFF_FFFFu32, 0xFFFF_FFFFu32],
            [0x0000_0000u32, 0x0000_0000u32, 0x0000_0000u32, 0x0000_0000u32],
        ),
        // Pair 4: High/Low boundary values
        (
            [0x7FFF_FFFFu32, 0x8000_0000u32, 0x0000_0001u32, 0x8000_0001u32],
            [0x1234_5678u32, 0x9ABC_DEF0u32, 0x0FED_CBA9u32, 0x8765_4321u32],
        ),
    ];

    for (p_idx, (guest_pat, host_pat)) in pattern_pairs.iter().enumerate() {
        let host_flag = Arc::new(AtomicI32::new(-1));
        let guest_flag = Arc::new(AtomicI32::new(-1));
        let share = Arc::new([
            AtomicU32::new(0),
            AtomicU32::new(0),
            AtomicU32::new(0),
            AtomicU32::new(0),
        ]);
        let stop = Arc::new(AtomicBool::new(false));

        let host_flag_g = host_flag.clone();
        let guest_flag_g = guest_flag.clone();
        let share_g = share.clone();
        let stop_g = stop.clone();
        let gp = *guest_pat;

        let guest_handle = thread::spawn(move || {
            let mut passes = 0usize;
            guest_flag_g.store(0, Ordering::SeqCst);

            while !stop_g.load(Ordering::Relaxed) {
                if host_flag_g.load(Ordering::SeqCst) == 0 {
                    for i in 0..4 {
                        share_g[i].store(gp[i], Ordering::SeqCst);
                    }
                    passes += 1;
                    guest_flag_g.store(passes as i32, Ordering::SeqCst);
                }
                thread::yield_now();
            }
            passes
        });

        // Wait for guest ready
        while guest_flag.load(Ordering::SeqCst) == -1 {
            thread::yield_now();
        }

        let iterations = 1000;
        let mut host_passes = 0;
        let hp = *host_pat;

        for _ in 0..iterations {
            for i in 0..4 {
                share[i].store(hp[i], Ordering::SeqCst);
            }
            host_flag.store(0, Ordering::SeqCst);

            // Read back share buffer — must strictly be either host pattern or guest pattern
            for i in 0..4 {
                let val = share[i].load(Ordering::SeqCst);
                let is_host = val == hp[i];
                let is_guest = val == gp[i];
                assert!(
                    is_host || is_guest,
                    "Pattern pair {}: torn or corrupted read in slot {}: val={:#010X}, expected host={:#010X} or guest={:#010X}",
                    p_idx, i, val, hp[i], gp[i]
                );
            }
            host_passes += 1;
            thread::yield_now();
        }

        let deadline = std::time::Instant::now() + std::time::Duration::from_millis(500);
        while guest_flag.load(Ordering::SeqCst) <= 0 && std::time::Instant::now() < deadline {
            thread::yield_now();
        }

        stop.store(true, Ordering::SeqCst);
        host_flag.store(-1, Ordering::SeqCst);
        let guest_passes = guest_handle.join().expect("Guest thread panicked");

        assert_eq!(host_passes, iterations);
        assert!(
            guest_passes > 0,
            "Pattern pair {}: Guest executed 0 passes",
            p_idx
        );
    }
}

#[test]
fn challenge_contention_high_concurrency_4_threads() {
    // 4 concurrent threads writing distinct patterns to share_0..3 simultaneously
    let share = Arc::new([
        AtomicU32::new(0),
        AtomicU32::new(0),
        AtomicU32::new(0),
        AtomicU32::new(0),
    ]);
    let stop = Arc::new(AtomicBool::new(false));

    let patterns = [
        [0x1111_0001u32, 0x1111_0002u32, 0x1111_0003u32, 0x1111_0004u32],
        [0x2222_0001u32, 0x2222_0002u32, 0x2222_0003u32, 0x2222_0004u32],
        [0x3333_0001u32, 0x3333_0002u32, 0x3333_0003u32, 0x3333_0004u32],
        [0x4444_0001u32, 0x4444_0002u32, 0x4444_0003u32, 0x4444_0004u32],
    ];

    let mut handles = Vec::new();
    for pat in patterns.iter().copied() {
        let share_clone = share.clone();
        let stop_clone = stop.clone();

        handles.push(thread::spawn(move || {
            let mut writes = 0usize;
            while !stop_clone.load(Ordering::Relaxed) {
                for i in 0..4 {
                    share_clone[i].store(pat[i], Ordering::SeqCst);
                }
                writes += 1;
                thread::yield_now();
            }
            writes
        }));
    }

    // Main validator thread reads share_0..3 for 2,000 iterations
    let iterations = 2000;
    for iter in 0..iterations {
        for i in 0..4 {
            let val = share[i].load(Ordering::SeqCst);
            if val != 0 {
                let matches_any = patterns.iter().any(|p| p[i] == val);
                assert!(
                    matches_any,
                    "Iteration {}: Torn word in slot {}: val={:#010X} does not match any thread pattern",
                    iter, i, val
                );
            }
        }
        thread::yield_now();
    }

    stop.store(true, Ordering::SeqCst);
    for (i, h) in handles.into_iter().enumerate() {
        let count = h.join().expect("Worker thread panicked");
        assert!(count > 0, "Thread {} made no progress", i);
    }
}

#[test]
fn challenge_contention_direct_bus_ram_multi_threaded() {
    // Wrap SystemBus in Arc<Mutex<SystemBus>> to simulate host driver and guest engine
    // writing and reading fep_buffer_start (0o001000000 + 6..10) concurrently.
    let bus = Arc::new(Mutex::new(SystemBus::new(RomImage::empty())));
    let stop = Arc::new(AtomicBool::new(false));

    let fep_buf_addr = Address(LifeSupportManager::FEP_BUFFER_ADDR);
    let host_pat = [0xAAAA_0001u32, 0xAAAA_0002u32, 0xAAAA_0003u32, 0xAAAA_0004u32];
    let guest_pat = [0x5555_0001u32, 0x5555_0002u32, 0x5555_0003u32, 0x5555_0004u32];

    let bus_guest = bus.clone();
    let stop_guest = stop.clone();
    let guest_handle = thread::spawn(move || {
        let mut passes = 0usize;
        while !stop_guest.load(Ordering::Relaxed) {
            {
                let mut b = bus_guest.lock().unwrap();
                for (i, &val) in guest_pat.iter().enumerate() {
                    b.write_word(
                        fep_buf_addr + 6 + (i as u32),
                        Word::new(CdrCode::Next, DataType::Fixnum, val),
                    );
                }
            }
            passes += 1;
            thread::yield_now();
        }
        passes
    });

    let iterations = 1000;
    let mut host_passes = 0;
    for _ in 0..iterations {
        {
            let mut b = bus.lock().unwrap();
            for (i, &val) in host_pat.iter().enumerate() {
                b.write_word(
                    fep_buf_addr + 6 + (i as u32),
                    Word::new(CdrCode::Next, DataType::Fixnum, val),
                );
            }
        }
        host_passes += 1;

        // Verify that memory never returns corrupted or uninitialized words
        {
            let b = bus.lock().unwrap();
            for i in 0..4 {
                let w = b.read_word(fep_buf_addr + 6 + (i as u32));
                assert_eq!(w.tag(), DataType::Fixnum, "Tag must remain Fixnum");
                let data = w.data();
                assert!(
                    data == host_pat[i] || data == guest_pat[i],
                    "Bus memory corruption in slot {}: data={:#010X}",
                    i, data
                );
            }
        }
        thread::yield_now();
    }

    stop.store(true, Ordering::SeqCst);
    let guest_passes = guest_handle.join().expect("Guest thread panicked");

    assert_eq!(host_passes, iterations);
    assert!(guest_passes > 0, "Guest thread must have made progress");
}

// ============================================================================
// 2. Signal Synchronization & Race Conditions
// ============================================================================

#[test]
fn challenge_signal_simultaneous_host_and_guest_assertion() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial state: both signals clear
    assert_eq!(bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data(), 0);
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), 0);

    // 1. Host asserts ColdLoadInputSignal by enqueuing a keystroke
    let sent = ls.send_cold_load_key(&mut bus, 'X');
    assert!(sent);
    let h2g = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(h2g & ColdLoadInputSignal, ColdLoadInputSignal);

    // 2. Concurrently, Guest CPU asserts ColdLoadOutputSignal via %coprocessor-write 0o1010
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let write_inst = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal));
    cpu.execute_instruction(write_inst, Pc::default(), &mut bus).unwrap();

    // 3. Verify both signals co-exist without mutual destruction
    let h2g_after = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    let g2h_after = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(
        h2g_after & ColdLoadInputSignal,
        ColdLoadInputSignal,
        "Host-to-guest signal must be intact"
    );
    assert_eq!(
        g2h_after & ColdLoadOutputSignal,
        ColdLoadOutputSignal,
        "Guest-to-host signal must be intact"
    );

    // 4. Host polls: must acknowledge and clear GUEST_TO_HOST_SIGNALS while leaving HOST_TO_GUEST_SIGNALS intact
    ls.poll(&mut bus);
    let g2h_polled = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    let h2g_polled = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(g2h_polled, 0, "Poll must clear acknowledged guest signal");
    assert_eq!(
        h2g_polled & ColdLoadInputSignal,
        ColdLoadInputSignal,
        "Host signal must remain for guest to consume"
    );

    // 5. Guest reads console input available via %coprocessor-read 0o1210
    let read_inst = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1210);
    cpu.execute_instruction(read_inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Symbol);
    assert_eq!(cpu.state.tos.data(), 0o001011005); // Symbol T
}

#[test]
fn challenge_signal_rapid_burst_and_interleaved_clearing() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Host sends a rapid burst of characters
    let test_str = "SHOW STATUS\r";
    for ch in test_str.chars() {
        let sent = ls.send_cold_load_key(&mut bus, ch);
        assert!(sent, "Failed to send character '{}'", ch);

        // Even if guest prematurely clears HOST_TO_GUEST_SIGNALS...
        bus.write_word(
            comm_base + slot::HOST_TO_GUEST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, 0),
        );

        // ...%coprocessor-read 0o1210 MUST still return Symbol T because keyboard queue is non-empty!
        let read_inst = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1210);
        cpu.execute_instruction(read_inst, Pc::default(), &mut bus).unwrap();
        assert_eq!(
            cpu.state.tos.tag(),
            DataType::Symbol,
            "Must return Symbol T due to queue put != take"
        );
        assert_eq!(
            cpu.state.tos.data(),
            0o001011005,
            "Must return Symbol T (0o001011005)"
        );
    }
}

#[test]
fn challenge_signal_all_8_signals_concurrent_assertion() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let all_8_signals = ColdLoadInputSignal
        | ColdLoadOutputSignal
        | ConsoleInputSignal
        | ConsoleOutputSignal
        | DiskSignal
        | HostFileSignal
        | NetworkSignal
        | CommandSignal;
    assert_eq!(all_8_signals, 0x0000_00FF);

    // 1. Assert all 8 signals in both directions
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, all_8_signals),
    );
    bus.write_word(
        comm_base + slot::GUEST_TO_HOST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, all_8_signals),
    );

    // 2. Guest executes WaitForEvent (%coprocessor-read 0o1211)
    cpu.waiting_for_event = true;
    let wait_read = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1211);
    cpu.execute_instruction(wait_read, Pc::default(), &mut bus).unwrap();
    assert!(!cpu.waiting_for_event, "CPU must unblock on pending signals");
    assert!(cpu.interrupt_pending, "CPU interrupt must be asserted");

    // 3. Life support poll dispatches to all channels and clears guest_to_host_signals
    ls.poll(&mut bus);
    let g2h = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(g2h, 0, "All guest signals must be acknowledged and cleared");

    // Host signals remain intact for guest
    let h2g = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(h2g, all_8_signals);
}

#[test]
fn challenge_signal_wait_for_event_race_unblocking() {
    let mut bus = SystemBus::new(RomImage::empty());
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Case A: Signal arrives BEFORE guest executes %coprocessor-write 0o1211
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, NetworkSignal),
    );
    let wait_write = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1211);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(wait_write, Pc::default(), &mut bus).unwrap();

    // CPU must NOT enter waiting_for_event because signal was already pending!
    assert!(
        !cpu.waiting_for_event,
        "CPU must not sleep if signal was already asserted"
    );
    assert!(cpu.interrupt_pending, "Interrupt must be triggered immediately");

    // Case B: No signal -> CPU enters waiting_for_event
    cpu.interrupt_pending = false;
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
    );
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(wait_write, Pc::default(), &mut bus).unwrap();
    assert!(cpu.waiting_for_event, "CPU must enter wait state when no signals are set");

    // Signal arrives -> %coprocessor-read 0o1211 senses signal and unblocks CPU
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadInputSignal),
    );
    let wait_read = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1211);
    cpu.execute_instruction(wait_read, Pc::default(), &mut bus).unwrap();
    assert!(!cpu.waiting_for_event, "CPU must be unblocked by signal");
    assert!(cpu.interrupt_pending, "Interrupt must be flagged");
}

// ============================================================================
// 3. Reset Request Count Edge Cases
// ============================================================================

#[test]
fn challenge_reset_count_u32_max_overflow_wrapping() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Guard markers in adjacent memory slots
    let slot_194 = comm_base + 194;
    let slot_196 = comm_base + 196;
    bus.write_word(slot_194, Word::new(CdrCode::Next, DataType::Fixnum, 0x1111_2222));
    bus.write_word(slot_196, Word::new(CdrCode::Next, DataType::Fixnum, 0x3333_4444));

    // Test 1: Wrap at u32::MAX (0xFFFF_FFFF -> 0)
    ls.set_device_prom_reset_request_count(&mut bus, u32::MAX);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), u32::MAX);

    // Issue DevicePROMReset
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
    );
    ls.poll(&mut bus);

    // Count must wrap cleanly to 0
    let wrapped_count = ls.read_device_prom_reset_request_count(&bus);
    assert_eq!(
        wrapped_count, 0,
        "u32::MAX + 1 must wrap to 0 via wrapping_add"
    );

    // Adjacent memory must remain intact
    assert_eq!(bus.read_word(slot_194).data(), 0x1111_2222, "Slot 194 corrupted");
    assert_eq!(bus.read_word(slot_196).data(), 0x3333_4444, "Slot 196 corrupted");

    // Test 2: Increment from 0 -> 1 via BootReset
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 1);

    // Test 3: Wrap at i32::MAX (0x7FFF_FFFF -> 0x8000_0000)
    ls.set_device_prom_reset_request_count(&mut bus, i32::MAX as u32);
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(
        ls.read_device_prom_reset_request_count(&bus),
        0x8000_0000u32,
        "i32::MAX + 1 must become 0x8000_0000"
    );
    assert_eq!(bus.read_word(slot_194).data(), 0x1111_2222);
    assert_eq!(bus.read_word(slot_196).data(), 0x3333_4444);
}

#[test]
fn challenge_reset_request_complex_interleaving_and_chunk_rewind() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let fep_buf_addr = Address(LifeSupportManager::FEP_BUFFER_ADDR);

    // Construct a synthetic 20,000-word kernel across 3 chunks:
    // Chunk 0: 8192 words (0xAAAA_xxxx)
    // Chunk 1: 8192 words (0xBBBB_xxxx)
    // Chunk 2: 3616 words (0xCCCC_xxxx)
    let total_words = 20000;
    let mut kernel_words = Vec::with_capacity(total_words);
    for i in 0..total_words {
        let prefix = if i < 8192 {
            0xAAAA_0000
        } else if i < 16384 {
            0xBBBB_0000
        } else {
            0xCCCC_0000
        };
        kernel_words.push(Word::new(
            CdrCode::Next,
            DataType::Fixnum,
            prefix | ((i as u32) & 0xFFFF),
        ));
    }
    ls.kernel_rom_words = kernel_words;

    // Step 1: BootReset -> loads Chunk 0, rewinds offset to 0 -> count 0 -> 1
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 1);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    // Verify Chunk 0 payload
    assert_eq!(bus.read_word(fep_buf_addr + 0).data(), 0xAAAA_0000);
    assert_eq!(bus.read_word(fep_buf_addr + 8191).data(), 0xAAAA_1FFF);

    // Step 2: Interleaved AreYouThere -> acknowledged, does NOT change chunk offset, count remains 1
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::AreYouThere as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 1);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

    // Step 3: DevicePROMReset -> loads Chunk 1 -> count 1 -> 2
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 2);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    // Verify Chunk 1 payload
    assert_eq!(bus.read_word(fep_buf_addr + 0).data(), 0xBBBB_2000);
    assert_eq!(bus.read_word(fep_buf_addr + 8191).data(), 0xBBBB_3FFF);

    // Step 4: Interleaved ReadNVRAM -> acknowledged, count remains 2
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::ReadNVRAM as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 2);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

    // Step 5: DevicePROMReset -> loads Chunk 2 (3616 words) -> count 2 -> 3
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 3);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    // Verify Chunk 2 payload
    assert_eq!(bus.read_word(fep_buf_addr + 0).data(), 0xCCCC_4000);
    assert_eq!(bus.read_word(fep_buf_addr + 3615).data(), 0xCCCC_4E1F);

    // Step 6: DevicePROMReset past end -> zero words copied, no overflow/panic, count 3 -> 4
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::DevicePROMReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 4);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

    // Step 7: FEPReset -> FEP running, count remains 4
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 4);
    assert_eq!(ls.read_fep_status(&bus).status, FEPStatus::Running);
    assert_eq!(
        bus.read_word(comm_base + slot::GUEST_STATUS).data(),
        GuestStatus::Running as u32
    );

    // Step 8: BootReset while running -> rewinds chunk offset back to 0, loads Chunk 0, count 4 -> 5
    bus.write_word(
        comm_base + slot::RESET_REQUEST,
        Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::BootReset as u32),
    );
    ls.poll(&mut bus);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 5);
    assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
    assert_eq!(bus.read_word(fep_buf_addr + 0).data(), 0xAAAA_0000);
    assert_eq!(bus.read_word(fep_buf_addr + 8191).data(), 0xAAAA_1FFF);
}

#[test]
fn challenge_reset_request_unknown_opcodes_and_tampered_values() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let initial_count = ls.read_device_prom_reset_request_count(&bus);
    assert_eq!(initial_count, 0);
    let initial_fep_stat = ls.read_fep_status(&bus);
    let initial_guest_stat = bus.read_word(comm_base + slot::GUEST_STATUS).data();

    // Test a series of invalid/tampered reset codes
    let invalid_codes: [i32; 8] = [
        999,
        -99,
        12345,
        -12345,
        i32::MAX,
        i32::MIN,
        0x5555_5555,
        (-0x1234_5678i32),
    ];

    for &code in &invalid_codes {
        bus.write_word(
            comm_base + slot::RESET_REQUEST,
            Word::new(CdrCode::Next, DataType::Fixnum, code as u32),
        );
        ls.poll(&mut bus);

        // Count must NOT be incremented
        assert_eq!(
            ls.read_device_prom_reset_request_count(&bus),
            0,
            "Invalid reset code {} should not increment reset count",
            code
        );

        // FEP and guest status must not be corrupted
        assert_eq!(ls.read_fep_status(&bus), initial_fep_stat);
        assert_eq!(
            bus.read_word(comm_base + slot::GUEST_STATUS).data(),
            initial_guest_stat
        );
    }
}

#[test]
fn challenge_pulse_mailbox_rapid_alternation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Alternating 100 pulses of INIT (BootReset) and RESET (FEPReset)
    for cycle in 0..100 {
        // 1. Pulse INIT
        ls.pulse_mailbox(&mut bus, comm_area::vme::MERLIN_VME_MAILBOX_INIT);
        assert_eq!(
            bus.read_word(comm_base + slot::RESET_REQUEST).signed_data(),
            ResetRequest::BootReset as i32
        );
        assert_eq!(ls.read_fep_status(&bus).status, FEPStatus::Halted);
        assert_eq!(
            bus.read_word(comm_base + slot::GUEST_STATUS).data(),
            GuestStatus::Initializing as u32
        );

        // Poll to process BootReset
        ls.poll(&mut bus);
        assert_eq!(
            ls.read_device_prom_reset_request_count(&bus),
            (cycle + 1) as u32,
            "Reset count must track each BootReset pulse monotonically"
        );
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);

        // 2. Pulse RESET
        ls.pulse_mailbox(&mut bus, comm_area::vme::MERLIN_VME_MAILBOX_RESET);
        assert_eq!(
            bus.read_word(comm_base + slot::RESET_REQUEST).signed_data(),
            ResetRequest::FEPReset as i32
        );

        // Poll to process FEPReset
        ls.poll(&mut bus);
        assert_eq!(
            ls.read_device_prom_reset_request_count(&bus),
            (cycle + 1) as u32,
            "FEPReset must not increment device_prom_reset_request_count"
        );
        assert_eq!(bus.read_word(comm_base + slot::RESET_REQUEST).data(), 0);
        assert_eq!(ls.read_fep_status(&bus).status, FEPStatus::Running);
        assert_eq!(
            bus.read_word(comm_base + slot::GUEST_STATUS).data(),
            GuestStatus::Running as u32
        );
    }
}

#[test]
fn challenge_contention_buffer_boundaries_and_adjacent_ram_isolation() {
    // Adversarially stress-test ContentionBuffer boundary conditions:
    // 1. Exact address calculation across all 20 structure words.
    // 2. Pre-guard words immediately before base (base - 1, base - 2).
    // 3. Post-guard words immediately after word 19 (base + 20, base + 21, base + 22).
    // 4. Concurrent multi-threaded contention loop operating on ContentionBuffer,
    //    confirming 100% data integrity and ZERO corruption in adjacent memory.
    let mut initial_bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut initial_bus, HostPersonality::UX1200, None, None, None, 0);

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let fep_buf_ptr = initial_bus.read_word(comm_base + slot::FEP_BUFFER_START).data();
    let fep_buf_addr = comm_area::from_emb_ptr(fep_buf_ptr);
    assert_eq!(fep_buf_addr, Address(LifeSupportManager::FEP_BUFFER_ADDR));

    let cb = comm_area::ContentionBuffer::new(fep_buf_addr);

    // Verify exact offsets for all 20 words
    assert_eq!(cb.host_flag_addr(), fep_buf_addr + 0);
    assert_eq!(cb.guest_flag_addr(), fep_buf_addr + 1);
    for i in 0..4 {
        assert_eq!(cb.guest_word_addr(i), fep_buf_addr + 2 + (i as u32));
        assert_eq!(cb.share_word_addr(i), fep_buf_addr + 6 + (i as u32));
        assert_eq!(cb.host_word_addr(i), fep_buf_addr + 10 + (i as u32));
        assert_eq!(cb.seen_word_addr(i), fep_buf_addr + 14 + (i as u32));
    }
    assert_eq!(cb.guest_passes_addr(), fep_buf_addr + 18);
    assert_eq!(cb.host_values_addr(), fep_buf_addr + 19);

    // Write sentinel guards outside the 20-word ContentionBuffer boundary
    let pre_guard_1 = fep_buf_addr - 1;
    let pre_guard_2 = fep_buf_addr - 2;
    let post_guard_0 = fep_buf_addr + (comm_area::contention::TOTAL_WORDS as u32);
    let post_guard_1 = fep_buf_addr + (comm_area::contention::TOTAL_WORDS as u32) + 1;
    let post_guard_2 = fep_buf_addr + (comm_area::contention::TOTAL_WORDS as u32) + 2;

    let sentinel_pre1 = Word::new(CdrCode::Next, DataType::Character, 0x1111_AAAA);
    let sentinel_pre2 = Word::new(CdrCode::Jump, DataType::Fixnum, 0x2222_BBBB);
    let sentinel_post0 = Word::new(CdrCode::Next, DataType::Symbol, 0x3333_CCCC);
    let sentinel_post1 = Word::new(CdrCode::Normal, DataType::Locative, 0x4444_DDDD);
    let sentinel_post2 = Word::new(CdrCode::Next, DataType::Fixnum, 0x5555_EEEE);

    initial_bus.write_word(pre_guard_1, sentinel_pre1);
    initial_bus.write_word(pre_guard_2, sentinel_pre2);
    initial_bus.write_word(post_guard_0, sentinel_post0);
    initial_bus.write_word(post_guard_1, sentinel_post1);
    initial_bus.write_word(post_guard_2, sentinel_post2);

    // Initialize ContentionBuffer words
    cb.write_host_flag(&mut initial_bus, -1);
    cb.write_guest_flag(&mut initial_bus, -1);
    cb.write_guest_passes(&mut initial_bus, 0);
    cb.write_host_values(&mut initial_bus, 0);

    let guest_pattern = [0x5501_5501u32, 0x5502_5502u32, 0x5503_5503u32, 0x5504_5504u32];
    let host_pattern = [0xAA01_AA01u32, 0xAA02_AA02u32, 0xAA03_AA03u32, 0xAA04_AA04u32];

    for i in 0..4 {
        initial_bus.write_word(cb.guest_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, guest_pattern[i]));
        initial_bus.write_word(cb.host_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, host_pattern[i]));
        initial_bus.write_word(cb.share_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, 0));
        initial_bus.write_word(cb.seen_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, 0));
    }

    let bus = Arc::new(Mutex::new(initial_bus));

    // Concurrently run guest and host threads hammering the buffer
    let bus_guest = bus.clone();
    let guest_handle = thread::spawn(move || {
        // Wait for start
        loop {
            let hf = {
                let b = bus_guest.lock().unwrap();
                cb.read_host_flag(&b)
            };
            if hf == 0 {
                break;
            }
            thread::yield_now();
        }

        // Acknowledge ready
        {
            let mut b = bus_guest.lock().unwrap();
            cb.write_guest_flag(&mut b, 0);
        }

        let mut passes = 0u32;
        loop {
            {
                let mut b = bus_guest.lock().unwrap();
                if cb.read_host_flag(&b) != 0 {
                    break;
                }
                for (i, &pat_word) in guest_pattern.iter().enumerate() {
                    b.write_word(cb.share_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, pat_word));
                }
                passes += 1;
                cb.write_guest_passes(&mut b, passes);
            }
            thread::yield_now();
        }

        {
            let mut b = bus_guest.lock().unwrap();
            cb.write_guest_flag(&mut b, 1);
        }
        passes
    });

    // Host starts test
    {
        let mut b = bus.lock().unwrap();
        cb.write_host_flag(&mut b, 0);
    }

    // Wait for guest ready
    loop {
        let gf = {
            let b = bus.lock().unwrap();
            cb.read_guest_flag(&b)
        };
        if gf == 0 {
            break;
        }
        thread::yield_now();
    }

    // Contention passes
    let mut host_passes = 0;
    while host_passes < 300 || {
        let b = bus.lock().unwrap();
        cb.read_guest_passes(&b) < 30
    } {
        {
            let mut b = bus.lock().unwrap();
            for (i, &pat_word) in host_pattern.iter().enumerate() {
                b.write_word(cb.share_word_addr(i), Word::new(CdrCode::Next, DataType::Fixnum, pat_word));
            }
        }
        host_passes += 1;
        thread::yield_now();
    }

    // Stop guest
    {
        let mut b = bus.lock().unwrap();
        cb.write_host_flag(&mut b, -1);
    }

    // Wait for guest completion
    loop {
        let gf = {
            let b = bus.lock().unwrap();
            cb.read_guest_flag(&b)
        };
        if gf != 0 {
            break;
        }
        thread::yield_now();
    }

    let guest_passes = guest_handle.join().expect("Guest thread panicked");
    assert!(guest_passes >= 30, "Guest must have executed at least 30 passes");

    // CRUCIAL ASSERTION: Verify that adjacent boundary memory outside the 20-word buffer is 100% UNTOUCHED!
    let b = bus.lock().unwrap();
    assert_eq!(b.read_word(pre_guard_1), sentinel_pre1, "pre_guard_1 corrupted by ContentionBuffer!");
    assert_eq!(b.read_word(pre_guard_2), sentinel_pre2, "pre_guard_2 corrupted by ContentionBuffer!");
    assert_eq!(b.read_word(post_guard_0), sentinel_post0, "post_guard_0 corrupted by ContentionBuffer!");
    assert_eq!(b.read_word(post_guard_1), sentinel_post1, "post_guard_1 corrupted by ContentionBuffer!");
    assert_eq!(b.read_word(post_guard_2), sentinel_post2, "post_guard_2 corrupted by ContentionBuffer!");
}
