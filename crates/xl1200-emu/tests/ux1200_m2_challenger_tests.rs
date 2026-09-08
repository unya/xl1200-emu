//! Adversarial Challenger Test Suite: Milestone 2 — FEP Diagnostic & Status Probing Harness
//!
//! Independent empirical challenge of:
//! 1. Memory geometry constants against canonical `genera-original/sun/sun-ux-support/src/life.h`
//! 2. Slave buffer memory pattern stress testing (32-bit, 16-bit, 8-bit, walking 1s, walking 0s, edge values)
//! 3. CPU wait unblocking & slave trigger behavior verification
//! 4. Signal orthogonality and individual unblock capabilities
//! 5. FEP status truth-table verification and reset counter isolation

use ivory_core::address::Address;
use ivory_core::cpu::Pc;
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::life_support::comm_area::{
    slot, vme, ColdLoadInputSignal, ColdLoadOutputSignal, CommandSignal, ConsoleInputSignal,
    ConsoleOutputSignal, DiskSignal, FepCommStatus, FEPStatus, HostFileSignal, NetworkSignal,
    EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

// ============================================================================
// 1. Memory Geometry Constants vs Canonical life.h
// ============================================================================

#[test]
fn challenge_vme_constants_canonical_life_h_alignment() {
    // Canonical constants from genera-original/sun/sun-ux-support/src/life.h:
    // Line 77: MERLIN_II_VME_SLAVE_BUFFER_SIZE = 256 * 1024 * sizeof(long) = 1,048,576 bytes (0x100000)
    // Line 78: MERLIN_II_VME_SLAVE_TRIGGER_SIZE = 64 * sizeof(long) = 256 bytes (0x100)
    // Line 79: MERLIN_II_VME_COMM_AREA_SIZE = (64 * 1024 * sizeof(long)) - MERLIN_II_VME_SLAVE_TRIGGER_SIZE = 261,888 bytes (0x3FF00)
    // Line 80: MERLIN_II_VME_COMM_AREA_BASE = MERLIN_II_VME_SLAVE_BUFFER_SIZE - MERLIN_II_VME_COMM_AREA_SIZE - MERLIN_II_VME_SLAVE_TRIGGER_SIZE = 786,432 bytes (0xC0000)
    // Line 81: MERLIN_II_VME_MMAP_SIZE = MERLIN_II_VME_COMM_AREA_SIZE + MERLIN_VME_SLAVE_TRIGGER_SIZE = 262,144 bytes (0x40000)
    // Line 91: MERLIN_II_VME_SLAVE_BUFFER_BASE = 0xfac00000
    // Line 92: MERLIN_II_VME_MAILBOX_ADDRESS = 0xfad00000

    assert_eq!(vme::MERLIN_II_VME_SLAVE_BUFFER_BASE, 0xFAC0_0000);
    assert_eq!(vme::MERLIN_II_VME_MAILBOX_ADDRESS, 0xFAD0_0000);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_BUFFER_BYTES, 1_048_576);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_BUFFER_WORDS, 262_144);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_TRIGGER_BYTES, 256);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_TRIGGER_WORDS, 64);
    assert_eq!(vme::MERLIN_II_VME_COMM_AREA_BYTES, 261_888);
    assert_eq!(vme::MERLIN_II_VME_COMM_AREA_WORDS, 65_472);
    assert_eq!(vme::MERLIN_II_VME_COMM_AREA_BASE_OFFSET, 0xC0000);
    assert_eq!(vme::MERLIN_II_VME_COMM_AREA_BASE_WORD_OFFSET, 196_608);

    // Trigger area offset in slave buffer = COMM_AREA_BASE + COMM_AREA_BYTES = 0xC0000 + 0x3FF00 = 0xFFF00
    let trigger_offset = vme::MERLIN_II_VME_COMM_AREA_BASE_OFFSET + vme::MERLIN_II_VME_COMM_AREA_BYTES;
    assert_eq!(trigger_offset, 0xFFF00);
    assert_eq!(vme::MERLIN_II_VME_SLAVE_TRIGGER_OFFSET, 0xFFF00);

    // Mathematical sanity: trigger offset + trigger bytes == slave buffer bytes
    assert_eq!(
        vme::MERLIN_II_VME_SLAVE_TRIGGER_OFFSET + vme::MERLIN_II_VME_SLAVE_TRIGGER_BYTES,
        vme::MERLIN_II_VME_SLAVE_BUFFER_BYTES
    );

    // Merlin-I constants (UX400S) from life.h:
    // Line 71: MERLIN_VME_SLAVE_BUFFER_SIZE = 32 * 1024 * sizeof(long) = 131,072 bytes (0x20000)
    // Line 72: MERLIN_VME_SLAVE_TRIGGER_SIZE = 64 * sizeof(long) = 256 bytes (0x100)
    // Line 73: MERLIN_VME_COMM_AREA_SIZE = (16 * 1024 * sizeof(long)) - MERLIN_VME_SLAVE_TRIGGER_SIZE = 65,280 bytes
    // Line 74: MERLIN_VME_COMM_AREA_BASE = 0x10000 = 65,536 bytes
    // Line 89: MERLIN_VME_SLAVE_BUFFER_BASE = 0xfadc0000
    // Line 90: MERLIN_VME_MAILBOX_ADDRESS = 0xfade0000
    assert_eq!(vme::MERLIN_VME_SLAVE_BUFFER_BASE, 0xFADC_0000);
    assert_eq!(vme::MERLIN_VME_MAILBOX_ADDRESS, 0xFADE_0000);
    assert_eq!(vme::MERLIN_VME_SLAVE_BUFFER_BYTES, 131_072);
    assert_eq!(vme::MERLIN_VME_SLAVE_BUFFER_WORDS, 32_768);
    assert_eq!(vme::MERLIN_VME_COMM_AREA_BYTES, 65_280);
    assert_eq!(vme::MERLIN_VME_COMM_AREA_WORDS, 16_320);
    assert_eq!(vme::MERLIN_VME_COMM_AREA_BASE_OFFSET, 0x10000);
    assert_eq!(vme::MERLIN_VME_COMM_AREA_BASE_WORD_OFFSET, 0x4000);
}

// ============================================================================
// 2. Slave Buffer Memory Pattern Stress Testing
// ============================================================================

#[test]
fn challenge_slave_buffer_full_pattern_matrix_32bit() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let test_base = Address(0o001040000);

    // 1. All 10 canonical checkerboard patterns from test.c (lines 571-580):
    let test_c_checkerboards: [u32; 10] = [
        0x5555_5555,
        0xAAAA_AAAA, // -0x55555556
        0x3333_3333,
        0xCCCC_CCCC, // -0x33333334
        0x0F0F_0F0F,
        0xF0F0_F0F0, // -0xF0F0F10
        0x00FF_00FF,
        0xFF00_FF00, // -0xFF0100
        0x0000_FFFF,
        0xFFFF_0000, // -0x10000
    ];

    for (idx, &pat) in test_c_checkerboards.iter().enumerate() {
        bus.write_word(test_base + (idx as u32), Word::new(CdrCode::Next, DataType::Fixnum, pat));
    }
    for (idx, &pat) in test_c_checkerboards.iter().enumerate() {
        let read = bus.read_word(test_base + (idx as u32)).data();
        assert_eq!(read, pat, "Checkerboard pattern {} mismatch", idx);
    }

    // 2. Walking 1s (all 32 positions):
    let walking_base = test_base + 100;
    for bit in 0..32 {
        let val = 1u32 << bit;
        bus.write_word(walking_base + bit, Word::new(CdrCode::Next, DataType::Fixnum, val));
    }
    for bit in 0..32 {
        let expected = 1u32 << bit;
        assert_eq!(
            bus.read_word(walking_base + bit).data(),
            expected,
            "Walking 1s at bit {} mismatch",
            bit
        );
    }

    // 3. Walking 0s (all 32 inverted positions):
    let walking_zero_base = test_base + 200;
    for bit in 0..32 {
        let val = !(1u32 << bit);
        bus.write_word(walking_zero_base + bit, Word::new(CdrCode::Next, DataType::Fixnum, val));
    }
    for bit in 0..32 {
        let expected = !(1u32 << bit);
        assert_eq!(
            bus.read_word(walking_zero_base + bit).data(),
            expected,
            "Walking 0s at bit {} mismatch",
            bit
        );
    }

    // 4. Critical edge and corner values:
    let edge_values: [u32; 10] = [
        0x0000_0000,
        0xFFFF_FFFF,
        0x7FFF_FFFF,
        0x8000_0000,
        0x0000_0001,
        0x8000_0001,
        0x7FFF_FFFE,
        0x5A5A_5A5A,
        0xA5A5_A5A5,
        0xDEAD_BEEF,
    ];
    let edge_base = test_base + 300;
    for (idx, &val) in edge_values.iter().enumerate() {
        bus.write_word(edge_base + (idx as u32), Word::new(CdrCode::Next, DataType::Fixnum, val));
    }
    for (idx, &val) in edge_values.iter().enumerate() {
        assert_eq!(
            bus.read_word(edge_base + (idx as u32)).data(),
            val,
            "Edge value {} mismatch",
            idx
        );
    }
}

#[test]
fn challenge_slave_buffer_subword_cross_width_consistency() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let test_addr = Address(0o001043000);

    // Helper functions modeling slave_write / slave_compare across widths
    // 32-bit word: [Byte 3 (MSB), Byte 2, Byte 1, Byte 0 (LSB)]
    let pack_bytes = |b3: u8, b2: u8, b1: u8, b0: u8| -> u32 {
        ((b3 as u32) << 24) | ((b2 as u32) << 16) | ((b1 as u32) << 8) | (b0 as u32)
    };

    let pack_halfwords = |hi: u16, lo: u16| -> u32 {
        ((hi as u32) << 16) | (lo as u32)
    };

    // Test 1: Write full 32-bit word, verify 16-bit and 8-bit slices
    let w32 = 0x1234_5678u32;
    bus.write_word(test_addr, Word::new(CdrCode::Next, DataType::Fixnum, w32));
    let read_val = bus.read_word(test_addr).data();
    assert_eq!((read_val & 0xFFFF) as u16, 0x5678);
    assert_eq!(((read_val >> 16) & 0xFFFF) as u16, 0x1234);
    assert_eq!((read_val & 0xFF) as u8, 0x78);
    assert_eq!(((read_val >> 8) & 0xFF) as u8, 0x56);
    assert_eq!(((read_val >> 16) & 0xFF) as u8, 0x34);
    assert_eq!(((read_val >> 24) & 0xFF) as u8, 0x12);

    // Test 2: Subword byte mutation isolation
    // Modify only byte 2 (bits 23:16) from 0x34 to 0xAA
    let mut cur = bus.read_word(test_addr).data();
    cur = (cur & !0x00FF_0000) | (0xAAu32 << 16);
    bus.write_word(test_addr, Word::new(CdrCode::Next, DataType::Fixnum, cur));

    let modified = bus.read_word(test_addr).data();
    assert_eq!((modified & 0xFF) as u8, 0x78, "Byte 0 must be unchanged");
    assert_eq!(((modified >> 8) & 0xFF) as u8, 0x56, "Byte 1 must be unchanged");
    assert_eq!(((modified >> 16) & 0xFF) as u8, 0xAA, "Byte 2 must be updated to 0xAA");
    assert_eq!(((modified >> 24) & 0xFF) as u8, 0x12, "Byte 3 must be unchanged");

    // Test 3: Subword halfword mutation isolation
    // Modify only low halfword (bits 15:0) to 0xBEEF
    let mut cur2 = bus.read_word(test_addr).data();
    cur2 = pack_halfwords(((cur2 >> 16) & 0xFFFF) as u16, 0xBEEF);
    bus.write_word(test_addr, Word::new(CdrCode::Next, DataType::Fixnum, cur2));

    let modified2 = bus.read_word(test_addr).data();
    assert_eq!((modified2 & 0xFFFF) as u16, 0xBEEF, "Low halfword updated");
    assert_eq!(((modified2 >> 16) & 0xFFFF) as u16, 0x12AA, "High halfword unchanged");

    // Test 4: Extreme subword values (all 0s, all 1s, alternating sign bits)
    let extremes = [
        pack_bytes(0x00, 0xFF, 0x7F, 0x80),
        pack_bytes(0xFF, 0x00, 0x80, 0x7F),
        pack_halfwords(0x7FFF, 0x8000),
        pack_halfwords(0x8000, 0x7FFF),
    ];
    for (i, &ex) in extremes.iter().enumerate() {
        let addr = test_addr + (i as u32 + 10);
        bus.write_word(addr, Word::new(CdrCode::Next, DataType::Fixnum, ex));
        assert_eq!(bus.read_word(addr).data(), ex);
    }
}

// ============================================================================
// 3. CPU Wait Unblocking & Slave Trigger Verification
// ============================================================================

#[test]
fn challenge_cpu_wait_unblocking_via_signals_in_step() {
    let mut bus = SystemBus::new(RomImage::empty());
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Ensure no signals pending
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
    );

    // 2. Put CPU into wait state via %coprocessor-write 0o1211
    let wait_write = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1211);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(wait_write, Pc::default(), &mut bus).unwrap();
    assert!(cpu.waiting_for_event);
    assert!(!cpu.interrupt_pending);

    // 3. Stepping CPU while no signals asserts remains in waiting state
    let cycle_before = cpu.state.cycle_count;
    cpu.step(&mut bus).unwrap();
    assert!(cpu.waiting_for_event, "CPU must remain waiting when signals == 0");
    assert!(!cpu.interrupt_pending);
    assert_eq!(cpu.state.cycle_count, cycle_before + 1, "Cycle count increments during idle step");

    // 4. Host asserts ColdLoadInputSignal
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadInputSignal),
    );

    // 5. Next CPU step detects signal, unblocks waiting_for_event, and sets interrupt_pending
    // (Note: does not panic or fault if PC points to valid instruction)
    let unblock_res = cpu.check_wait_unblock(&bus);
    assert!(unblock_res, "check_wait_unblock must return true");
    assert!(!cpu.waiting_for_event, "waiting_for_event must be false");
    assert!(cpu.interrupt_pending, "interrupt_pending must be true");
}

#[test]
fn challenge_empirical_slave_trigger_write_does_not_unblock_alone() {
    // Empirical adversarial investigation of the worker's claim:
    // "VME slave trigger area (0xFFF00): writing trigger word simulates VME interrupt,
    //  unblocking guest CPU wait state (waiting_for_event = false, interrupt_pending = true)."
    //
    // The worker's test passed because it set HOST_TO_GUEST_SIGNALS = NetworkSignal
    // at the same time it wrote to trigger_addr!
    // Here we test whether writing to trigger_addr WITHOUT setting HOST_TO_GUEST_SIGNALS
    // can unblock the CPU.
    let mut bus = SystemBus::new(RomImage::empty());
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // 1. Enter wait state with HOST_TO_GUEST_SIGNALS = 0
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, 0),
    );
    let wait_write = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1211);
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    cpu.execute_instruction(wait_write, Pc::default(), &mut bus).unwrap();
    assert!(cpu.waiting_for_event);

    // 2. Write to worker's trigger address (0o001011000 + 64)
    let worker_trigger_addr = Address(0o001011000 + (vme::MERLIN_II_VME_SLAVE_TRIGGER_WORDS as u32));
    bus.write_word(worker_trigger_addr, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Check wait unblock: CPU is STILL waiting!
    assert!(!cpu.check_wait_unblock(&bus), "Worker trigger write does NOT unblock CPU without signal");
    assert!(cpu.waiting_for_event);
    assert!(!cpu.interrupt_pending);

    // 3. Write to canonical architectural trigger address (0o001011000 + 65,472)
    let canon_trigger_addr = Address(0o001011000 + (vme::MERLIN_II_VME_COMM_AREA_WORDS as u32));
    bus.write_word(canon_trigger_addr, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    // Check wait unblock: CPU is STILL waiting!
    assert!(!cpu.check_wait_unblock(&bus), "Canonical trigger write does NOT unblock CPU without signal");
    assert!(cpu.waiting_for_event);
    assert!(!cpu.interrupt_pending);

    // 4. PROOF: Only asserting HOST_TO_GUEST_SIGNALS actually unblocks the CPU in the emulator
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, NetworkSignal),
    );
    assert!(cpu.check_wait_unblock(&bus), "Setting HOST_TO_GUEST_SIGNALS genuinely unblocks CPU");
    assert!(!cpu.waiting_for_event);
    assert!(cpu.interrupt_pending);
}

#[test]
fn challenge_all_8_signals_independently_unblock_cpu() {
    let mut bus = SystemBus::new(RomImage::empty());
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let signals = [
        ("ColdLoadInput", ColdLoadInputSignal),
        ("ColdLoadOutput", ColdLoadOutputSignal),
        ("ConsoleInput", ConsoleInputSignal),
        ("ConsoleOutput", ConsoleOutputSignal),
        ("Disk", DiskSignal),
        ("HostFile", HostFileSignal),
        ("Network", NetworkSignal),
        ("Command", CommandSignal),
    ];

    for (name, sig) in signals {
        let mut cpu = IvoryCpu::new();
        cpu.reset();

        // Put into wait state with no signals
        bus.write_word(
            comm_base + slot::HOST_TO_GUEST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, 0),
        );
        let wait_write = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1211);
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        cpu.execute_instruction(wait_write, Pc::default(), &mut bus).unwrap();
        assert!(cpu.waiting_for_event, "CPU must be waiting for {}", name);
        assert!(!cpu.interrupt_pending);

        // Assert only this signal
        bus.write_word(
            comm_base + slot::HOST_TO_GUEST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, sig),
        );

        // Unblock via check_wait_unblock
        let unblocked = cpu.check_wait_unblock(&bus);
        assert!(unblocked, "Signal {} failed to unblock CPU", name);
        assert!(!cpu.waiting_for_event, "Signal {} did not clear waiting_for_event", name);
        assert!(cpu.interrupt_pending, "Signal {} did not set interrupt_pending", name);

        // Clear signals for next test
        bus.write_word(
            comm_base + slot::HOST_TO_GUEST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, 0),
        );
    }
}

// ============================================================================
// 4. Comm Area & FEP Status Truth-Table Verification
// ============================================================================

#[test]
fn challenge_fep_status_truth_table_exhaustive() {
    // Test the complete boolean matrix of (status, busy, error) -> is_prompt_ready()
    let statuses = [
        (FEPStatus::Running, true),
        (FEPStatus::Halted, false),
        (FEPStatus::Idle, false),
        (FEPStatus::from(42), false),
    ];

    for (st, status_allows_ready) in statuses {
        for busy in [false, true] {
            for error in [false, true] {
                for cursor in [false, true] {
                    for lisp in [false, true] {
                        let mut comm_st = FepCommStatus::new(st);
                        comm_st.busy = busy;
                        comm_st.error = error;
                        comm_st.cursor = cursor;
                        comm_st.lisp_is_loaded = lisp;

                        let expected_ready = status_allows_ready && !busy && !error;
                        assert_eq!(
                            comm_st.is_prompt_ready(),
                            expected_ready,
                            "Failed for state: status={:?}, busy={}, error={}, cursor={}, lisp={}",
                            st, busy, error, cursor, lisp
                        );
                    }
                }
            }
        }
    }
}

#[test]
fn challenge_device_prom_reset_count_isolated_from_signals() {
    let mut bus = SystemBus::new(RomImage::empty());
    let ls = LifeSupportManager::init(&mut bus, HostPersonality::UX1200, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // Initial count is 0
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 0);

    // Set count to 42
    ls.set_device_prom_reset_request_count(&mut bus, 42);
    assert_eq!(ls.read_device_prom_reset_request_count(&bus), 42);

    // Rapidly toggle signals in slot 19 (HOST_TO_GUEST_SIGNALS) and slot 17 (GUEST_TO_HOST_SIGNALS)
    for sig in [
        ColdLoadInputSignal,
        ConsoleInputSignal,
        DiskSignal,
        NetworkSignal,
        0xFFFF_FFFF,
        0,
    ] {
        bus.write_word(
            comm_base + slot::HOST_TO_GUEST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, sig),
        );
        bus.write_word(
            comm_base + slot::GUEST_TO_HOST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, sig),
        );
        // Slot 195 must be completely untouched
        assert_eq!(
            ls.read_device_prom_reset_request_count(&bus),
            42,
            "Reset request count corrupted by signal write {:#X}",
            sig
        );
    }
}
