//! Empirical Stress Tests for Milestone 2:
//! Signal Synchronization, Channel Concurrency, and Wait-Loop Unblocking.
//!
//! Objectives:
//! 1. Test concurrent signals: assert multiple signal bits simultaneously
//!    (Disk bit 4, Network bit 6, ColdLoad bit 1) in slot 17; verify that
//!    %coprocessor-write 0o1010 and LifeSupportManager::poll handle and clear them
//!    without corrupting slot 21 (CHANNEL_TABLE) or dropping signals.
//! 2. Test CPU wait-loop unblocking: verify CPU waiting on event unblocks the instant
//!    host_to_guest_signals becomes non-zero.

use ivory_core::address::Address;
use ivory_core::cpu::Pc;
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::life_support::cold_load::ColdLoadOpcode;
use xl1200_emu::life_support::comm_area::{
    self, slot, ColdLoadInputSignal, ColdLoadOutputSignal, ConsoleInputSignal,
    ConsoleOutputSignal, DiskSignal, NetworkSignal, EMB_COMM_AREA_ADDRESS, NULL_EMB_PTR,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

// ============================================================================
// 1. Concurrent Signals in Slot 17 & Non-Corruption of Slot 21
// ============================================================================

#[test]
fn test_concurrent_signals_assertion_and_preservation_of_slot_21() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial state: Slot 21 (CHANNEL_TABLE) points to ColdLoad channel header
    let orig_slot_21 = bus.read_word(comm_base + slot::CHANNEL_TABLE);
    assert_ne!(orig_slot_21.data(), NULL_EMB_PTR, "Slot 21 must point to channel table");
    assert_eq!(slot::CHANNEL_TABLE, 21, "Channel table slot must be 21");
    assert_eq!(slot::GUEST_TO_HOST_SIGNALS, 17, "Guest to host signals slot must be 17");

    // Guard surrounding slots with sentinel values to detect any buffer overruns or offset confusion
    let sentinel_18 = Word::new(CdrCode::Next, DataType::Fixnum, 0x1818_1818);
    let sentinel_19 = Word::new(CdrCode::Next, DataType::Fixnum, 0x1919_1919);
    let sentinel_20 = Word::new(CdrCode::Next, DataType::Fixnum, 0x2020_2020);
    let sentinel_22 = Word::new(CdrCode::Next, DataType::Fixnum, 0x2222_2222);

    bus.write_word(comm_base + 18, sentinel_18);
    bus.write_word(comm_base + 19, sentinel_19);
    bus.write_word(comm_base + 20, sentinel_20);
    bus.write_word(comm_base + 22, sentinel_22);

    // 1. Simultaneously assert Disk (bit 4, 0x10) and Network (bit 6, 0x40) in slot 17
    let initial_signals = DiskSignal | NetworkSignal;
    bus.write_word(
        comm_base + slot::GUEST_TO_HOST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, initial_signals),
    );

    // Verify slot 17 has initial signals
    assert_eq!(
        bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(),
        0x10 | 0x40
    );

    // 2. Guest executes %coprocessor-write 0o1010 asserting ColdLoad bit 1 (0x02)
    let inst_write_1010 = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();

    // 3. Verify slot 17 now holds the bitwise union: Disk (bit 4) | Network (bit 6) | ColdLoad (bit 1)
    let expected_combined = DiskSignal | NetworkSignal | ColdLoadOutputSignal; // 0x10 | 0x40 | 0x02 = 0x52
    let slot_17_val = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(
        slot_17_val, expected_combined,
        "Slot 17 must contain all asserted signals (0x{:02x}) without dropping any (got 0x{:02x})",
        expected_combined, slot_17_val
    );

    // 4. Critical verification: Slot 21 (CHANNEL_TABLE) MUST NOT be modified or corrupted!
    let slot_21_val = bus.read_word(comm_base + slot::CHANNEL_TABLE);
    assert_eq!(
        slot_21_val, orig_slot_21,
        "Slot 21 (CHANNEL_TABLE) was corrupted by %coprocessor-write 0o1010! Expected {:?}, got {:?}",
        orig_slot_21, slot_21_val
    );

    // Verify surrounding sentinel slots are untouched
    assert_eq!(bus.read_word(comm_base + 18), sentinel_18, "Slot 18 was corrupted");
    assert_eq!(bus.read_word(comm_base + 19), sentinel_19, "Slot 19 was corrupted");
    assert_eq!(bus.read_word(comm_base + 20), sentinel_20, "Slot 20 was corrupted");
    assert_eq!(bus.read_word(comm_base + 22), sentinel_22, "Slot 22 was corrupted");

    // 5. Poll life-support and verify it handles and clears slot 17 without touching slot 21
    ls.poll(&mut bus);

    let slot_17_cleared = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(slot_17_cleared, 0, "LifeSupportManager::poll must clear slot 17 to 0");

    let slot_21_after_poll = bus.read_word(comm_base + slot::CHANNEL_TABLE);
    assert_eq!(
        slot_21_after_poll, orig_slot_21,
        "Slot 21 (CHANNEL_TABLE) was corrupted during LifeSupportManager::poll!"
    );
    assert_eq!(bus.read_word(comm_base + 18), sentinel_18);
    assert_eq!(bus.read_word(comm_base + 19), sentinel_19);
    assert_eq!(bus.read_word(comm_base + 20), sentinel_20);
    assert_eq!(bus.read_word(comm_base + 22), sentinel_22);
}

#[test]
fn test_concurrent_signals_queue_processing_and_no_dropped_signals() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let orig_slot_21 = bus.read_word(comm_base + slot::CHANNEL_TABLE);

    // 1. Write an actual drawing command to the ColdLoadChannel display_output_queue
    let cl_addr = comm_area::from_emb_ptr(orig_slot_21.data());
    let disp_q_ptr = bus.read_word(cl_addr + 4).data();
    assert_ne!(disp_q_ptr, NULL_EMB_PTR);
    let disp_q_addr = comm_area::from_emb_ptr(disp_q_ptr);

    // Deposit DrawChar 'Q' into display queue
    let draw_cmd = (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('Q' as u32);
    let disp_queue = xl1200_emu::life_support::queue::EmbQueue::init(&mut bus, disp_q_addr, 4, 128, -1);
    assert!(disp_queue.put_word(&mut bus, draw_cmd));
    assert_eq!(disp_queue.filled(&bus), 1);

    // 2. Assert concurrent signals: Disk (bit 4), Network (bit 6), ColdLoad (bit 1)
    let combined_signals = DiskSignal | NetworkSignal | ColdLoadOutputSignal;
    bus.write_word(
        comm_base + slot::GUEST_TO_HOST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, combined_signals),
    );

    // 3. LifeSupportManager poll
    ls.poll(&mut bus);

    // 4. Verify display queue was drained and processed
    assert_eq!(disp_queue.filled(&bus), 0, "Display output queue must be drained by poll");
    let terminal_char = ls.cold_load.terminal.grid[0][0].ch;
    assert_eq!(terminal_char, 'Q', "Terminal must have rendered character 'Q'");

    // 5. Verify slot 17 was cleared to 0
    let remaining_sig = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(remaining_sig, 0, "Slot 17 must be cleared to 0 after polling all concurrent signals");

    // 6. Verify slot 21 is completely intact
    assert_eq!(bus.read_word(comm_base + slot::CHANNEL_TABLE), orig_slot_21);
}

#[test]
fn test_coprocessor_write_1010_preserves_concurrent_signals_when_written_zero_or_repeated() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let orig_slot_21 = bus.read_word(comm_base + slot::CHANNEL_TABLE);

    let inst_write_1010 = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);

    // Pre-assert Disk (bit 4) and Network (bit 6)
    let signals = DiskSignal | NetworkSignal;
    bus.write_word(
        comm_base + slot::GUEST_TO_HOST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, signals),
    );

    // Write 0 to 0o1010: must preserve pre-asserted signals without clobbering them
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();

    let cur_sigs = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(cur_sigs, signals, "Writing 0 must preserve existing signals");
    assert_eq!(bus.read_word(comm_base + slot::CHANNEL_TABLE), orig_slot_21);

    // Repeated write of DiskSignal: idempotent bitwise OR
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, DiskSignal));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();
    assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), signals);
    assert_eq!(bus.read_word(comm_base + slot::CHANNEL_TABLE), orig_slot_21);

    // Write ColdLoadOutputSignal: accumulates without dropping Disk or Network
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();
    assert_eq!(
        bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(),
        signals | ColdLoadOutputSignal
    );
    assert_eq!(bus.read_word(comm_base + slot::CHANNEL_TABLE), orig_slot_21);
}

// ============================================================================
// 2. CPU Wait-Loop Unblocking
// ============================================================================

#[test]
fn test_cpu_wait_loop_unblocks_the_instant_signals_become_nonzero() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial state: No host-to-guest signals in slot 19
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Place a NOP at current PC
    let test_pc = Address(0o1000);
    cpu.state.pc = Pc::new(test_pc, ivory_core::cpu::Phase::Even);
    // Instruction tag 0o60: packed NOP / simple instruction
    let packed_nop = Word::new(CdrCode::Next, DataType::from_bits(0o60), 0);
    bus.write_word(test_pc, packed_nop);

    // 1. CPU enters wait-for-event state via %coprocessor-write 0o1211
    let inst_wait = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1211);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(inst_wait, Pc::default(), &mut bus).unwrap();

    assert!(cpu.waiting_for_event, "CPU must be in waiting_for_event state");
    assert!(!cpu.interrupt_pending, "interrupt_pending must initially be false");

    // 2. Step the CPU 5 times: verify it burns cycles and does NOT advance PC
    let initial_cycles = cpu.state.cycle_count;
    for i in 1..=5 {
        cpu.step(&mut bus).unwrap();
        assert!(cpu.waiting_for_event, "CPU must remain waiting on step {}", i);
        assert_eq!(cpu.state.pc.address, test_pc, "PC must not advance while waiting");
        assert_eq!(cpu.state.cycle_count, initial_cycles + i, "Cycles must increment while waiting");
        assert!(!cpu.interrupt_pending, "interrupt_pending must remain false");
    }

    // 3. Assert a host-to-guest signal (Disk bit 4) in slot 19
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, DiskSignal),
    );

    // 4. The very next step(&mut bus) MUST unblock immediately and execute the instruction!
    let cycles_before_unblock = cpu.state.cycle_count;
    cpu.step(&mut bus).unwrap();

    // Verify:
    // - waiting_for_event is now FALSE
    // - interrupt_pending is now TRUE
    // - instruction was executed (PC advanced from Phase::Even to Phase::Odd)
    assert!(!cpu.waiting_for_event, "CPU waiting_for_event must unblock the instant signals become non-zero");
    assert!(cpu.interrupt_pending, "interrupt_pending must be asserted upon unblock");
    assert_eq!(cpu.state.pc.address, test_pc);
    assert_eq!(cpu.state.pc.phase, ivory_core::cpu::Phase::Odd, "Instruction must execute immediately upon unblock");
    assert_eq!(cpu.state.cycle_count, cycles_before_unblock + 1);
}

#[test]
fn test_cpu_wait_loop_unblocks_the_instant_send_key_is_called() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Clear host signals
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Place a packed instruction at test_pc
    let test_pc = Address(0o2000);
    cpu.state.pc = Pc::new(test_pc, ivory_core::cpu::Phase::Even);
    let packed_word = Word::new(CdrCode::Next, DataType::from_bits(0o60), 0);
    bus.write_word(test_pc, packed_word);

    // Put CPU into waiting state
    cpu.waiting_for_event = true;
    assert!(!cpu.check_wait_unblock(&bus));

    // Step while waiting: Burns cycle, PC does not advance
    cpu.step(&mut bus).unwrap();
    assert!(cpu.waiting_for_event);
    assert_eq!(cpu.state.pc.phase, ivory_core::cpu::Phase::Even);

    // Host injects a key into ColdLoadChannel
    assert!(ls.cold_load.send_key(&mut bus, 'K' as u32));

    // Verify slot 19 now has ColdLoadInputSignal (bit 0)
    let sigs = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(sigs & ColdLoadInputSignal, ColdLoadInputSignal);

    // Check check_wait_unblock: reports true, unblocks
    assert!(cpu.check_wait_unblock(&bus));
    assert!(!cpu.waiting_for_event);
    assert!(cpu.interrupt_pending);

    // Next step executes instruction immediately
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.pc.phase, ivory_core::cpu::Phase::Odd);
}

#[test]
fn test_cpu_wait_loop_unblocks_for_each_signal_bit_individually() {
    let signals_to_test = [
        ("ColdLoadInput", ColdLoadInputSignal),
        ("ConsoleInput", ConsoleInputSignal),
        ("Disk", DiskSignal),
        ("Network", NetworkSignal),
    ];

    for (name, sig_mask) in signals_to_test {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset();
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);

        // Clear signals
        bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

        // CPU enters wait
        cpu.waiting_for_event = true;
        assert!(
            !cpu.check_wait_unblock(&bus),
            "Must report waiting for {}",
            name
        );

        // Assert signal mask
        bus.write_word(
            comm_base + slot::HOST_TO_GUEST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, sig_mask),
        );

        // Must unblock immediately
        assert!(
            cpu.check_wait_unblock(&bus),
            "Signal {} (0x{:02x}) failed to unblock CPU wait loop",
            name, sig_mask
        );
        assert!(!cpu.waiting_for_event);
        assert!(cpu.interrupt_pending);
    }
}

#[test]
fn test_cpu_wait_event_bypassed_if_signals_already_pending() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Pre-assert multiple signals in slot 19
    let pending = DiskSignal | NetworkSignal;
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, pending),
    );

    // CPU executes %coprocessor-write 0o1211 (WaitForEvent)
    let inst_wait = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1211);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(inst_wait, Pc::default(), &mut bus).unwrap();

    // Because signals are already non-zero, CPU MUST NOT enter wait state
    assert!(
        !cpu.waiting_for_event,
        "CPU must not enter waiting_for_event when signals are already asserted"
    );
    assert!(
        cpu.interrupt_pending,
        "interrupt_pending must be asserted immediately when wait is bypassed"
    );
}

#[test]
fn test_stress_interleaved_concurrent_signals_and_polling_cycles() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let orig_slot_21 = bus.read_word(comm_base + slot::CHANNEL_TABLE);

    let inst_write_1010 = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);

    let signal_patterns = [
        ColdLoadOutputSignal,
        DiskSignal,
        NetworkSignal,
        ColdLoadOutputSignal | DiskSignal,
        DiskSignal | NetworkSignal,
        ColdLoadOutputSignal | NetworkSignal,
        ColdLoadOutputSignal | ConsoleOutputSignal | DiskSignal | NetworkSignal,
    ];

    for (round, &pattern) in signal_patterns.iter().cycle().take(50).enumerate() {
        // Assert signals via %coprocessor-write 0o1010
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, pattern));
        cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();

        // Check slot 17 contains at least pattern bits
        let cur = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
        assert_eq!(
            cur & pattern, pattern,
            "Round {}: Slot 17 missing pattern bits 0x{:02x} (has 0x{:02x})",
            round, pattern, cur
        );

        // Verify slot 21 is NEVER corrupted
        assert_eq!(
            bus.read_word(comm_base + slot::CHANNEL_TABLE),
            orig_slot_21,
            "Round {}: Slot 21 corrupted before poll!",
            round
        );

        // Poll life support
        ls.poll(&mut bus);

        // Verify slot 17 cleared to 0
        let cleared = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
        assert_eq!(cleared, 0, "Round {}: Slot 17 not cleared after poll!", round);

        // Verify slot 21 remains intact
        assert_eq!(
            bus.read_word(comm_base + slot::CHANNEL_TABLE),
            orig_slot_21,
            "Round {}: Slot 21 corrupted after poll!",
            round
        );
    }
}
