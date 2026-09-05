//! Milestone 2: Coprocessor Control Registers & Signal Synchronization Test Suite
//!
//! Verifies:
//! 1. Communication area signal slot alignment & bitmask constants
//! 2. %coprocessor-read (0o156) across registers (MicrosecondClock, CalendarClock,
//!    ConsoleInputAvailableP, WaitForEvent, MacIvory hardware registers)
//! 3. %coprocessor-write (0o157) across registers (HostInterrupt signal propagation,
//!    cache flush no-ops, WaitForEvent wait states)
//! 4. CPU wait-loop unblocking and interrupt pending assertion on incoming signals
//! 5. Multi-channel guest-to-host signal polling and clearing in LifeSupportManager
//! 6. End-to-end bidirectional handshake between host life support and guest CPU

use std::thread;
use std::time::Duration;

use ivory_core::address::Address;
use ivory_core::cpu::Pc;
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::life_support::comm_area::{
    self, slot, ColdLoadInputSignal, ColdLoadOutputSignal, CommandSignal, ConsoleInputSignal,
    ConsoleOutputSignal, DiskSignal, HostFileSignal, NetworkSignal, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

// ============================================================================
// 1. Signal Bitmask Constants and Slot Alignment
// ============================================================================

#[test]
fn test_m2_signal_bit_constants_and_slot_alignment() {
    // Verify slot offsets in embCommunicationArea match canonical embed.h specification
    assert_eq!(slot::GUEST_TO_HOST_SIGNALS, 17, "Slot 17 must be GUEST_TO_HOST_SIGNALS");
    assert_eq!(slot::LIVE_GUEST_TO_HOST_SIGNALS, 18, "Slot 18 must be LIVE_GUEST_TO_HOST_SIGNALS");
    assert_eq!(slot::HOST_TO_GUEST_SIGNALS, 19, "Slot 19 must be HOST_TO_GUEST_SIGNALS");
    assert_eq!(slot::LIVE_HOST_TO_GUEST_SIGNALS, 20, "Slot 20 must be LIVE_HOST_TO_GUEST_SIGNALS");
    assert_eq!(slot::CHANNEL_TABLE, 21, "Slot 21 must be CHANNEL_TABLE (must NOT conflict with signals)");

    // Verify signal bit definitions (32-bit masks)
    assert_eq!(comm_area::signal::COLD_LOAD_INPUT, 0x0000_0001, "Bit 0: ColdLoadInput");
    assert_eq!(comm_area::signal::COLD_LOAD_OUTPUT, 0x0000_0002, "Bit 1: ColdLoadOutput");
    assert_eq!(comm_area::signal::CONSOLE_INPUT, 0x0000_0004, "Bit 2: ConsoleInput");
    assert_eq!(comm_area::signal::CONSOLE_OUTPUT, 0x0000_0008, "Bit 3: ConsoleOutput");
    assert_eq!(comm_area::signal::DISK, 0x0000_0010, "Bit 4: Disk");
    assert_eq!(comm_area::signal::HOST_FILE, 0x0000_0020, "Bit 5: HostFile");
    assert_eq!(comm_area::signal::NETWORK, 0x0000_0040, "Bit 6: Network");
    assert_eq!(comm_area::signal::COMMAND, 0x0000_0080, "Bit 7: Command");

    // Verify PascalCase aliases match identical values
    assert_eq!(ColdLoadInputSignal, comm_area::signal::COLD_LOAD_INPUT);
    assert_eq!(ColdLoadOutputSignal, comm_area::signal::COLD_LOAD_OUTPUT);
    assert_eq!(ConsoleInputSignal, comm_area::signal::CONSOLE_INPUT);
    assert_eq!(ConsoleOutputSignal, comm_area::signal::CONSOLE_OUTPUT);
    assert_eq!(DiskSignal, comm_area::signal::DISK);
    assert_eq!(HostFileSignal, comm_area::signal::HOST_FILE);
    assert_eq!(NetworkSignal, comm_area::signal::NETWORK);
    assert_eq!(CommandSignal, comm_area::signal::COMMAND);
}

// ============================================================================
// 2. %coprocessor-read (0o156) Registers
// ============================================================================

#[test]
fn test_m2_coprocessor_read_microsecond_clock() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Coprocessor register 0o1002: MicrosecondClock
    let inst = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1002);
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();

    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    let t1 = cpu.state.tos.data();

    // Sleep briefly to ensure clock advances
    thread::sleep(Duration::from_millis(5));

    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    let t2 = cpu.state.tos.data();

    assert!(t2 >= t1, "Microsecond clock must advance monotonically: t1={}, t2={}", t1, t2);
}

#[test]
fn test_m2_coprocessor_read_calendar_clock() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Coprocessor register 0o1203: CalendarClock
    let inst = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1203);
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();

    assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
    let encoded = cpu.state.tos.data();

    // Decode bit fields per Genera calendar format:
    // (year - 1990) << 26 | month << 22 | day << 17 | hour << 12 | minute << 6 | second
    let sec = encoded & 0x3F;
    let min = (encoded >> 6) & 0x3F;
    let hour = (encoded >> 12) & 0x1F;
    let day = (encoded >> 17) & 0x1F;
    let month = (encoded >> 22) & 0x0F;
    let year_offset = (encoded >> 26) & 0x3F;

    assert!(sec < 60, "Seconds must be 0..59, got {}", sec);
    assert!(min < 60, "Minutes must be 0..59, got {}", min);
    assert!(hour < 24, "Hour must be 0..23, got {}", hour);
    assert!(day >= 1 && day <= 31, "Day must be 1..31, got {}", day);
    assert!(month >= 1 && month <= 12, "Month must be 1..12, got {}", month);
    assert!(year_offset >= 30, "Year offset from 1990 must be >= 30 for 2020+, got {}", year_offset);

    // Verify static helper produces matching format
    let clock_val = IvoryCpu::current_calendar_clock();
    let clock_month = (clock_val >> 22) & 0x0F;
    assert_eq!(clock_month, month);
}

#[test]
fn test_m2_coprocessor_read_console_input_available() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Ensure comm area initialized with 0 signals
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(comm_base + slot::COLD_LOAD_CHANNEL, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    let inst = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1210);

    // 1. Initially no input available -> returns Symbol NIL (0o001011000)
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Symbol);
    assert_eq!(cpu.state.tos.data(), 0o001011000, "Should return NIL when no input ready");

    // 2. Set ColdLoadInputSignal (bit 0) in HOST_TO_GUEST_SIGNALS -> returns Symbol T (0o001011005)
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadInputSignal));
    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Symbol);
    assert_eq!(cpu.state.tos.data(), 0o001011005, "Should return T when ColdLoadInputSignal asserted");

    // 3. Clear signals, but initialize ColdLoadChannel with a keystroke in queue
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    ls.cold_load.send_key(&mut bus, 'X' as u32);

    cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Symbol);
    assert_eq!(cpu.state.tos.data(), 0o001011005, "Should return T when keyboard queue has data");
}

#[test]
fn test_m2_coprocessor_read_wait_for_event_and_macivory_regs() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Coprocessor register 0o1211: WaitForEvent returns Symbol T
    let inst_wait = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1211);
    cpu.execute_instruction(inst_wait, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Symbol);
    assert_eq!(cpu.state.tos.data(), 0o001011005);

    // MacIvory hardware registers 0o1000..=0o1017 return Fixnum 0
    for reg in 0o1000..=0o1017 {
        if reg == 0o1002 {
            continue; // 0o1002 is MicrosecondClock
        }
        let inst_reg = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | reg);
        cpu.execute_instruction(inst_reg, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.tos.tag(), DataType::Fixnum);
        assert_eq!(cpu.state.tos.data(), 0, "MacIvory register 0o{:o} should return 0", reg);
    }
}

// ============================================================================
// 3. %coprocessor-write (0o157) Registers
// ============================================================================

#[test]
fn test_m2_coprocessor_write_host_interrupt_signal_propagation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial signals in slot 17 = 0
    bus.write_word(comm_base + slot::GUEST_TO_HOST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    let inst_write_1010 = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);

    // 1. Write ColdLoadOutputSignal (0x02) to register 0o1010
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();

    let sig1 = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(sig1, ColdLoadOutputSignal, "GUEST_TO_HOST_SIGNALS should contain ColdLoadOutputSignal");

    // 2. Write DiskSignal (0x10) to register 0o1010 -> should OR with existing signals
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, DiskSignal));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();

    let sig2 = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(sig2, ColdLoadOutputSignal | DiskSignal, "Signals must be bitwise OR'd non-destructively");

    // 3. Write 0 to register 0o1010 -> does not clobber existing signals
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(inst_write_1010, Pc::default(), &mut bus).unwrap();

    let sig3 = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(sig3, ColdLoadOutputSignal | DiskSignal, "Writing 0 must preserve existing signals");
}

#[test]
fn test_m2_coprocessor_write_cache_flushes_and_wait_event() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 1. FlushStackCache (0o1201) and FlushIDCaches (0o1202) are safe no-ops
    for reg in [0o1201, 0o1202] {
        let inst = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | reg);
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 12345));
        let sp_before = cpu.state.sp;
        cpu.execute_instruction(inst, Pc::default(), &mut bus).unwrap();
        assert_eq!(cpu.state.sp, sp_before - 1, "Stack must be popped by %coprocessor-write");
    }

    // 2. WaitForEvent (0o1211) when HOST_TO_GUEST_SIGNALS == 0 -> sets waiting_for_event
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    let inst_wait = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1211);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(inst_wait, Pc::default(), &mut bus).unwrap();
    assert!(cpu.waiting_for_event, "CPU should enter waiting_for_event state");

    // 3. WaitForEvent (0o1211) when HOST_TO_GUEST_SIGNALS != 0 -> immediately unblocked with interrupt_pending
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, ConsoleInputSignal));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(inst_wait, Pc::default(), &mut bus).unwrap();
    assert!(!cpu.waiting_for_event, "CPU should NOT enter waiting_for_event if signals pending");
    assert!(cpu.interrupt_pending, "CPU should have interrupt_pending asserted");
}

// ============================================================================
// 4. CPU Wait Loop Unblocking Mechanism
// ============================================================================

#[test]
fn test_m2_cpu_wait_loop_unblocking_mechanism() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Clear incoming signals
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Place CPU in wait state
    cpu.waiting_for_event = true;
    assert!(!cpu.check_wait_unblock(&bus), "Should report still waiting");

    // Step CPU: while waiting with no signals, CPU burns a cycle without executing instruction
    let cycles_before = cpu.state.cycle_count;
    let pc_before = cpu.state.pc;
    cpu.step(&mut bus).unwrap();
    assert_eq!(cpu.state.cycle_count, cycles_before + 1);
    assert_eq!(cpu.state.pc, pc_before, "PC should not advance while waiting");
    assert!(cpu.waiting_for_event);

    // Assert incoming host-to-guest signal (NetworkSignal)
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, NetworkSignal));

    // check_wait_unblock should immediately report unblocked
    assert!(cpu.check_wait_unblock(&bus), "Should report unblocked when signals set");
    assert!(!cpu.waiting_for_event, "waiting_for_event must be cleared");
    assert!(cpu.interrupt_pending, "interrupt_pending must be set");
}

// ============================================================================
// 5. Multi-Channel Signal Dispatch in LifeSupportManager
// ============================================================================

#[test]
fn test_m2_life_support_multi_channel_signal_dispatch() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Guest asserts multiple channels in GUEST_TO_HOST_SIGNALS
    let test_signals = ColdLoadOutputSignal | ConsoleOutputSignal | DiskSignal | NetworkSignal;
    bus.write_word(comm_base + slot::GUEST_TO_HOST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, test_signals));

    // Poll life support
    ls.poll(&mut bus);

    // LifeSupportManager::poll must acknowledge and clear GUEST_TO_HOST_SIGNALS to 0
    let remaining = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(remaining, 0, "LifeSupportManager::poll must clear GUEST_TO_HOST_SIGNALS to 0");
}

// ============================================================================
// 6. End-to-End Bidirectional Handshake
// ============================================================================

#[test]
fn test_m2_bidirectional_signal_handshake_end_to_end() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 1. Host deposits keystroke into ColdLoadChannel
    assert!(ls.cold_load.send_key(&mut bus, 'Z' as u32));

    // Verify HOST_TO_GUEST_SIGNALS bit 0 is asserted
    let h2g_sig = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(h2g_sig & ColdLoadInputSignal, ColdLoadInputSignal, "Host send_key must set ColdLoadInputSignal");

    // 2. Guest CPU checks console input availability via %coprocessor-read 0o1210
    let inst_read_avail = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1210);
    cpu.execute_instruction(inst_read_avail, Pc::default(), &mut bus).unwrap();
    assert_eq!(cpu.state.tos.tag(), DataType::Symbol);
    assert_eq!(cpu.state.tos.data(), 0o001011005, "Guest must observe T for input available");

    // 3. Guest acknowledges keystroke by clearing bit 0 in HOST_TO_GUEST_SIGNALS
    let cur_h2g = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, cur_h2g & !ColdLoadInputSignal));

    // 4. Guest writes response to display queue and asserts ColdLoadOutputSignal via %coprocessor-write 0o1010
    let inst_write_sig = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal));
    cpu.execute_instruction(inst_write_sig, Pc::default(), &mut bus).unwrap();

    let g2h_sig = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(g2h_sig & ColdLoadOutputSignal, ColdLoadOutputSignal, "Guest %coprocessor-write must assert ColdLoadOutputSignal");

    // 5. Host life support polls and clears guest signals
    ls.poll(&mut bus);
    let g2h_cleared = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(g2h_cleared, 0, "LifeSupportManager::poll must acknowledge and clear GUEST_TO_HOST_SIGNALS");
}
