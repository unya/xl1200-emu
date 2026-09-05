//! Empirical Challenger Stress Test Harness for Milestone 2.
//!
//! Thoroughly stress-tests:
//! 1. %coprocessor-read 0o1002 (microsecond clock monotonicity under high-iteration loop)
//! 2. %coprocessor-read 0o1203 (calendar clock bitfield layout & Gregorian affine conversion boundaries)
//! 3. %coprocessor-read 0o1210 (console input availability predicate isolation, queue wrap-around, and other-signal rejection)
//! 4. %coprocessor-read and %coprocessor-write 0o1211 (wait-for-event state transitions, idling cycle burn, signal unblock)
//! 5. %coprocessor-write 0o1010 (host interrupt signal propagation, multi-bit OR accumulation, zero-write preservation, slot 17 vs slot 21 fence isolation)
//! 6. Authentic bootloader signal lifecycle (clearing slot 19 bit 0, asserting slot 17 bit 1 via 0o1010)

use ivory_core::address::Address;
use ivory_core::cpu::Pc;
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::life_support::comm_area::{
    self, slot, ColdLoadInputSignal, ColdLoadOutputSignal, CommandSignal, ConsoleInputSignal,
    ConsoleOutputSignal, DiskSignal, NetworkSignal, EMB_COMM_AREA_ADDRESS, NULL_EMB_PTR,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::macivory::{generate_coprocessor_bootloader, COPROCESSOR_BOOT_ENTRY};

// ============================================================================
// 1. %coprocessor-read 0o1002: Microsecond Clock Monotonicity Stress
// ============================================================================

#[test]
fn test_challenger_microsecond_clock_monotonicity_stress_10000_iterations() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let inst_read_clock = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1002);

    let mut prev_time = 0u32;
    // Perform 10,000 consecutive reads
    for i in 0..10_000 {
        cpu.execute_instruction(inst_read_clock, Pc::default(), &mut bus).unwrap();
        let word = cpu.pop_stack(&mut bus);
        assert_eq!(word.tag(), DataType::Fixnum, "Microsecond clock must return Fixnum");
        assert_eq!(word.cdr(), CdrCode::Next, "Microsecond clock must have CdrCode::Next");
        let cur_time = word.data();

        if i > 0 {
            // Note: In 32-bit microsecond counter, wraparound occurs every ~71.5 minutes.
            // Within a tight loop, cur_time must be >= prev_time (or wraparound if near 2^32-1).
            if cur_time < prev_time {
                // If it wrapped around, diff should be consistent with 32-bit wrap
                let diff = (cur_time as u64 + (1u64 << 32)) - (prev_time as u64);
                assert!(diff < 10_000_000, "Clock jumped backwards unexpectedly: prev={}, cur={}", prev_time, cur_time);
            }
        }
        prev_time = cur_time;
    }
}

// ============================================================================
// 2. %coprocessor-read 0o1203: Calendar Clock Bitfield Layout & Affine Calendar
// ============================================================================

#[test]
fn test_challenger_calendar_clock_bitfield_layout_and_decoding() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let inst_cal = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1203);
    cpu.execute_instruction(inst_cal, Pc::default(), &mut bus).unwrap();

    let word = cpu.pop_stack(&mut bus);
    assert_eq!(word.tag(), DataType::Fixnum);
    assert_eq!(word.cdr(), CdrCode::Next);
    let val = word.data();

    // Genera bitfield extraction:
    // (year - 1990) << 26 | month << 22 | day << 17 | hour << 12 | minute << 6 | second
    let sec = val & 0x3F;
    let min = (val >> 6) & 0x3F;
    let hour = (val >> 12) & 0x1F;
    let day = (val >> 17) & 0x1F;
    let month = (val >> 22) & 0x0F;
    let year_offset = (val >> 26) & 0x3F;

    assert!(sec < 60, "Second must be in 0..59, got {}", sec);
    assert!(min < 60, "Minute must be in 0..59, got {}", min);
    assert!(hour < 24, "Hour must be in 0..23, got {}", hour);
    assert!(day >= 1 && day <= 31, "Day must be in 1..31, got {}", day);
    assert!(month >= 1 && month <= 12, "Month must be in 1..12, got {}", month);
    // Year 1990 + 36 = 2026
    assert!(year_offset >= 30 && year_offset <= 60, "Year offset must be plausible (2020..2050), got {}", year_offset);

    // Verify bitfield reconstructibility without loss
    let reconstructed = (year_offset << 26) | (month << 22) | (day << 17) | (hour << 12) | (min << 6) | sec;
    assert_eq!(val, reconstructed, "Calendar clock must pack cleanly into 32 bits without bit overlap");
}

#[test]
fn test_challenger_gregorian_affine_calendar_algorithm_oracle() {
    // Direct oracle test of Hinnant's Euclidean affine date algorithm for leap years and edge cases
    fn hinnant_date_from_days(total_days: i64) -> (i32, u32, u32) {
        let z = total_days + 719468;
        let era = (if z >= 0 { z } else { z - 146096 }) / 146097;
        let doe = (z - era * 146097) as u32;
        let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        let y = (yoe as i64) + era * 400;
        let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
        let mp = (5 * doy + 2) / 153;
        let day = doy - (153 * mp + 2) / 5 + 1;
        let month = if mp < 10 { mp + 3 } else { mp - 9 };
        let year = (if month <= 2 { y + 1 } else { y }) as i32;
        (year, month, day)
    }

    // Days since 1970-01-01:
    // 1970-01-01: day 0
    assert_eq!(hinnant_date_from_days(0), (1970, 1, 1));
    // 2000-01-01: 10957 days
    assert_eq!(hinnant_date_from_days(10957), (2000, 1, 1));
    // 2000-02-29: 11016 days (leap day in century year 2000)
    assert_eq!(hinnant_date_from_days(11016), (2000, 2, 29));
    // 2000-03-01: 11017 days
    assert_eq!(hinnant_date_from_days(11017), (2000, 3, 1));
    // 2024-02-29: 19782 days (recent leap day)
    assert_eq!(hinnant_date_from_days(19782), (2024, 2, 29));
    // 2024-03-01: 19783 days
    assert_eq!(hinnant_date_from_days(19783), (2024, 3, 1));
    // 2026-09-05: 20697 days (today!)
    assert_eq!(hinnant_date_from_days(20701), (2026, 9, 5));
}

// ============================================================================
// 3. %coprocessor-read 0o1210: Console Input Available Predicate Stress
// ============================================================================

#[test]
fn test_challenger_coprocessor_read_1210_signal_isolation_and_rejection() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let inst_read_avail = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1210);

    // Baseline: slot 19 is 0, no channels initialized -> must return Symbol NIL
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(comm_base + slot::COLD_LOAD_CHANNEL, Word::new(CdrCode::Next, DataType::Fixnum, NULL_EMB_PTR));

    cpu.execute_instruction(inst_read_avail, Pc::default(), &mut bus).unwrap();
    let res = cpu.pop_stack(&mut bus);
    assert_eq!(res.tag(), DataType::Symbol);
    assert_eq!(res.data(), 0o001011000, "Must return NIL when no signals and no queue");

    // Critical Isolation Test: Assert NON-ColdLoad signals (Console bit 2, Disk bit 4, Network bit 6, Command bit 7)
    // Register 0o1210 must NOT return T for other signals! It specifically checks for console/keyboard input.
    let other_signals = ConsoleInputSignal | DiskSignal | NetworkSignal | CommandSignal;
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, other_signals));

    cpu.execute_instruction(inst_read_avail, Pc::default(), &mut bus).unwrap();
    let res = cpu.pop_stack(&mut bus);
    assert_eq!(res.tag(), DataType::Symbol);
    assert_eq!(res.data(), 0o001011000, "0o1210 MUST return NIL when other signals are asserted but NOT ColdLoadInputSignal");

    // Now assert ColdLoadInputSignal (bit 0) along with others
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, other_signals | ColdLoadInputSignal));
    cpu.execute_instruction(inst_read_avail, Pc::default(), &mut bus).unwrap();
    let res = cpu.pop_stack(&mut bus);
    assert_eq!(res.tag(), DataType::Symbol);
    assert_eq!(res.data(), 0o001011005, "0o1210 MUST return Symbol T when ColdLoadInputSignal is asserted");
}

#[test]
fn test_challenger_coprocessor_read_1210_queue_wraparound_and_saturation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let inst_read_avail = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1210);

    // Clear host_to_guest_signals to 0 to test pure queue inspection path
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Initially queue is empty -> returns NIL
    cpu.execute_instruction(inst_read_avail, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.pop_stack(&mut bus).data(), 0o001011000);

    // Send a burst of 30 characters
    for ch in 'A'..='Z' {
        ls.cold_load.send_key(&mut bus, ch as u32);
    }
    // Clear signals so we solely test queue inspection
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    cpu.execute_instruction(inst_read_avail, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.pop_stack(&mut bus).data(), 0o001011005, "Must return T when queue has pending keys");

    // Manually advance take_index to equal put_index (simulating guest consuming all keys)
    let cl_ptr = bus.read_word(comm_base + slot::COLD_LOAD_CHANNEL).data();
    let cl_addr = comm_area::from_emb_ptr(cl_ptr);
    let kbd_ptr = bus.read_word(cl_addr + 3).data();
    let kbd_addr = comm_area::from_emb_ptr(kbd_ptr);

    let put = bus.read_word(kbd_addr + 2).data();
    bus.write_word(kbd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, put));

    cpu.execute_instruction(inst_read_avail, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.pop_stack(&mut bus).data(), 0o001011000, "Must return NIL once take_index reaches put_index");

    // Test ring buffer wrap-around where put < take:
    // Set take_index = 28, put_index = 4 (wrap around 32-element queue)
    bus.write_word(kbd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 4));
    bus.write_word(kbd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 28));

    cpu.execute_instruction(inst_read_avail, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.pop_stack(&mut bus).data(), 0o001011005, "Must return T when wrapped around (put < take)");
}

// ============================================================================
// 4. %coprocessor-read & write 0o1211: WaitForEvent Unblock Transitions
// ============================================================================

#[test]
fn test_challenger_wait_for_event_state_machine_and_unblocking() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let inst_read_wait = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1211);
    let inst_write_wait = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1211);

    // Scenario A: Signals == 0
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // %coprocessor-read 0o1211 returns Symbol T
    cpu.execute_instruction(inst_read_wait, Pc::default(), &mut bus).unwrap();
    let res = cpu.pop_stack(&mut bus);
    assert_eq!(res.tag(), DataType::Symbol);
    assert_eq!(res.data(), 0o001011005);
    assert!(!cpu.waiting_for_event);

    // %coprocessor-write 0o1211 enters waiting state when signals == 0
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(inst_write_wait, Pc::default(), &mut bus).unwrap();
    assert!(cpu.waiting_for_event, "CPU must enter wait state when writing to 0o1211 with no signals");

    // Step CPU: cycles advance, PC does not change
    let cycles_0 = cpu.state.cycle_count;
    let pc_0 = cpu.state.pc;
    for _ in 0..50 {
        cpu.step(&mut bus).unwrap();
    }
    assert_eq!(cpu.state.cycle_count, cycles_0 + 50);
    assert_eq!(cpu.state.pc, pc_0, "PC must NOT advance while waiting for event");
    assert!(cpu.waiting_for_event);

    // Now assert ANY host-to-guest signal (e.g. DiskSignal)
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, DiskSignal));

    // Step CPU: must immediately unblock and flag interrupt_pending
    cpu.step(&mut bus).unwrap();
    assert!(!cpu.waiting_for_event, "CPU must unblock upon observing non-zero host_to_guest_signals");
    assert!(cpu.interrupt_pending, "CPU must assert interrupt_pending upon unblock");

    // Scenario B: %coprocessor-write 0o1211 when signals are ALREADY non-zero
    // Should NOT enter waiting_for_event!
    cpu.interrupt_pending = false;
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(inst_write_wait, Pc::default(), &mut bus).unwrap();
    assert!(!cpu.waiting_for_event, "CPU must NOT enter waiting_for_event if signals are already pending");
    assert!(cpu.interrupt_pending, "CPU must set interrupt_pending");
}

// ============================================================================
// 5. %coprocessor-write 0o1010: Host Interrupt Propagation & Slot Integrity
// ============================================================================

#[test]
fn test_challenger_coprocessor_write_1010_slot_integrity_and_bit_accumulation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Verify slot layout: Slot 17 is GUEST_TO_HOST, Slot 21 is CHANNEL_TABLE
    let initial_channel_table = bus.read_word(comm_base + slot::CHANNEL_TABLE);
    assert_ne!(initial_channel_table.data(), NULL_EMB_PTR);

    // Place sentinels in adjacent memory slots
    let sent_16 = Word::new(CdrCode::Next, DataType::Fixnum, 0x1616_1616);
    let sent_18 = Word::new(CdrCode::Next, DataType::Fixnum, 0x1818_1818);
    bus.write_word(comm_base + 16, sent_16);
    bus.write_word(comm_base + 18, sent_18);
    bus.write_word(comm_base + slot::GUEST_TO_HOST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    let inst_write_1010 = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);

    // Step 1: Write ColdLoadOutputSignal (0x02)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), 0x02);

    // Step 2: Write ConsoleOutputSignal (0x08)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ConsoleOutputSignal));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), 0x02 | 0x08);

    // Step 3: Write DiskSignal (0x10) and NetworkSignal (0x40)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, DiskSignal | NetworkSignal));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();
    let accumulated = 0x02 | 0x08 | 0x10 | 0x40;
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), accumulated);

    // Step 4: Write 0 (should NOT erase pending signals)
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), accumulated, "Writing 0 must preserve pending signals");

    // Check sentinels and channel table: NO corruption
    assert_eq!(bus.read_word(comm_base + 16), sent_16, "Slot 16 must remain untouched");
    assert_eq!(bus.read_word(comm_base + 18), sent_18, "Slot 18 must remain untouched");
    assert_eq!(bus.read_word(comm_base + slot::CHANNEL_TABLE), initial_channel_table, "Slot 21 (CHANNEL_TABLE) must remain untouched");

    // Step 5: Host polls and clears
    ls.poll(&mut bus);
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), 0, "LifeSupportManager::poll must acknowledge and clear to 0");
}

// ============================================================================
// 6. Authentic Bootloader Signal Lifecycle Execution
// ============================================================================

#[test]
fn test_challenger_bootloader_signal_handshake_lifecycle() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Generate and install coprocessor bootloader
    let bootloader_words = generate_coprocessor_bootloader();
    for (i, word) in bootloader_words.iter().enumerate() {
        bus.write_word_ram(Address(COPROCESSOR_BOOT_ENTRY + i as u32), *word);
    }

    let mut cpu = IvoryCpu::new();
    cpu.reset();
    cpu.state.pc = Pc::new(Address(COPROCESSOR_BOOT_ENTRY), ivory_core::cpu::Phase::Even);

    // Initial state: queues are empty, signals are 0
    assert_eq!(bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data(), 0);
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), 0);

    // Step CPU in idle loop: should loop cleanly without crash
    for _ in 0..50 {
        cpu.step(&mut bus).unwrap();
    }

    // Host sends a keystroke 'Q' -> sets ColdLoadInputSignal (bit 0) in slot 19
    assert!(ls.cold_load.send_key(&mut bus, 'Q' as u32));
    let h2g = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(h2g & ColdLoadInputSignal, 0, "send_key must set ColdLoadInputSignal");

    // Step CPU until guest processes keystroke:
    // Guest should clear slot 19 bit 0 and assert slot 17 bit 1 (ColdLoadOutputSignal) via %coprocessor-write 0o1010
    let mut processed = false;
    for _ in 0..500 {
        cpu.step(&mut bus).unwrap();
        let g2h = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
        if g2h & ColdLoadOutputSignal != 0 {
            processed = true;
            break;
        }
    }
    assert!(processed, "Guest bootloader must assert ColdLoadOutputSignal via %coprocessor-write 0o1010");

    // Verify slot 19 bit 0 was cleared by guest
    let h2g_after = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(h2g_after & ColdLoadInputSignal, 0, "Guest bootloader must clear ColdLoadInputSignal after consumption");

    // Life support poll acknowledges and clears slot 17
    ls.poll(&mut bus);
    let g2h_after = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(g2h_after, 0, "LifeSupportManager::poll must clear GUEST_TO_HOST_SIGNALS");
}
