//! Challenger Empirical Test Suite for Milestone 2 (M2):
//! Authentic 1280-Byte DiskChannel & Partition Mounting.
//!
//! Stress-tests boundary conditions, error codes (EINVAL vs EIO),
//! multi-DAP truncation (>16 DAPs), non-contiguous guest buffers,
//! DiskSignal concurrency and preservation, and queue saturation.

use ivory_core::address::Address;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::life_support::comm_area::{
    self, slot, to_emb_ptr, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::disk::{
    DiskBacking, DiskChannel, DiskCmd, DiskStatus, FEP_PAGE_SIZE,
    WORDS_PER_PAGE_40,
};

pub const EINVAL: u32 = 22;
pub const EIO: u32 = 5;

// ============================================================================
// Challenge 1: Out-of-bounds page requests must return EINVAL (22)
// Per linux-vlm disks.c:356 and sun-ux ivory_disk.c:142
// ============================================================================
#[test]
fn challenge_out_of_bounds_page_request_returns_einval() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    // 10-page disk
    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);
    assert_eq!(disk.number_of_pages, 10);

    // Case 1A: page 15 > 10 (out of bounds)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 15));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    let err = bus.read_word(cmd_addr + 7).data();
    assert_eq!(
        err, EINVAL,
        "Authentic life-support (disks.c:356, ivory_disk.c:142) requires EINVAL (22) on OOB page, got {err}"
    );

    // Case 1B: page 8 + count 5 = 13 > 10 (overflows page limit)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 8));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 5));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    let err2 = bus.read_word(cmd_addr + 7).data();
    assert_eq!(
        err2, EINVAL,
        "Authentic life-support requires EINVAL (22) when page + count > number_of_pages, got {err2}"
    );

    // Case 1C: Arithmetic overflow on page + count (u32::MAX + 1)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, u32::MAX));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 320));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Lost as u32);
    let err3 = bus.read_word(cmd_addr + 7).data();
    assert_eq!(
        err3, EINVAL,
        "Authentic life-support requires EINVAL (22) on integer overflow, got {err3}"
    );
}

// ============================================================================
// Challenge 2: 0-count requests and empty DAP lists
// ============================================================================
#[test]
fn challenge_zero_count_and_empty_dap_handling() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);
    let buf_addr = Address(0o001060000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);

    // 2A: count = 0, n_addresses = 0 (completely empty command)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // count = 0
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // n_addresses = 0

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // 2B: count = 0, n_addresses = 1, DAP n_words = 0
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 8, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf_addr)));
    bus.write_word(cmd_addr + 9, Word::new(CdrCode::Next, DataType::Fixnum, 0));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // 2C: count = 1, but n_addresses = 0 (requesting 1 page with 0 DAPs to receive it)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 0));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // count = 1
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // n_addresses = 0

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    // Inspect what current implementation does
    let status_2c = bus.read_word(cmd_addr + 6).data();
    let err_2c = bus.read_word(cmd_addr + 7).data();
    println!("2C (count=1, n_addr=0): status={status_2c}, err={err_2c}");
}

// ============================================================================
// Challenge 3: Max 16 DAPs per command and behavior when n_addresses > 16
// ============================================================================
#[test]
fn challenge_more_than_16_daps_behavior() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);

    // Guest allocates 20 buffers of 16 words each = 320 words total (1 page)
    const NUM_DAPS: usize = 20;
    const WORDS_PER_DAP: u32 = 16;
    let mut buf_addrs = Vec::new();
    for i in 0..NUM_DAPS {
        buf_addrs.push(Address(0o001060000 + (i as u32) * 0o100));
    }

    // Populate guest buffers with known pattern
    for (dap_idx, &buf) in buf_addrs.iter().enumerate() {
        for w in 0..WORDS_PER_DAP {
            let val = ((dap_idx as u32 + 1) << 16) | w;
            bus.write_word(buf + w, Word::new(CdrCode::Next, DataType::Fixnum, val));
        }
    }

    // Write page 1 using 20 DAPs
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Write.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // Page 1
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 page
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, NUM_DAPS as u32)); // 20 DAPs

    for (dap_idx, &buf) in buf_addrs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(buf)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_DAP));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    let write_status = bus.read_word(cmd_addr + 6).data();
    println!("Write status for 20 DAPs: {write_status}");

    // Check disk backing: were all 20 DAPs written to disk?
    if let DiskBacking::Memory(ref mem) = disk.backing {
        let page1_off = FEP_PAGE_SIZE as usize;
        // Check DAP 0..15 (first 16 * 16 words = 256 words = 1024 bytes)
        let dap15_off = page1_off + 15 * (WORDS_PER_DAP as usize * 4);
        let val15 = u32::from_be_bytes([
            mem[dap15_off], mem[dap15_off + 1], mem[dap15_off + 2], mem[dap15_off + 3],
        ]);
        assert_eq!(val15, (16 << 16), "DAP 15 must be written to disk");

        // Check DAP 16 (17th DAP): words 256..271
        let dap16_off = page1_off + 16 * (WORDS_PER_DAP as usize * 4);
        let val16 = u32::from_be_bytes([
            mem[dap16_off], mem[dap16_off + 1], mem[dap16_off + 2], mem[dap16_off + 3],
        ]);
        println!("DAP 16 disk value: {val16:#010X} (expected {:#010X})", 17 << 16);
        let dap16_was_written = val16 == (17 << 16);
        assert!(
            dap16_was_written,
            "DEFECT CONFIRMED: Worker M2 disk.rs line 250/358 capped at 16 DAPs, silently dropping DAPs 16..20 while returning WonStatus!"
        );
    }
}

// ============================================================================
// Challenge 4: Non-contiguous, variable-sized guest buffers (32-bit untagged)
// ============================================================================
#[test]
fn challenge_non_contiguous_variable_sized_buffers_32bit() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);

    // 4 disjoint, non-sequential memory regions
    let buf_specs = [
        (Address(0o001065000), 50u32),   // Buffer C: 50 words
        (Address(0o001062000), 120u32),  // Buffer A: 120 words
        (Address(0o001077000), 30u32),   // Buffer D: 30 words
        (Address(0o001074000), 120u32),  // Buffer B: 120 words
    ];
    // Total words = 50 + 120 + 30 + 120 = 320 words (1 page)

    // Populate test patterns
    for (idx, &(addr, words)) in buf_specs.iter().enumerate() {
        for w in 0..words {
            let val = 0xAA00_0000 | ((idx as u32) << 16) | w;
            bus.write_word(addr + w, Word::new(CdrCode::Next, DataType::Fixnum, val));
        }
    }

    // Write to page 3
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Write.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 3));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 4));

    for (dap_idx, &(addr, words)) in buf_specs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, words));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);

    // Clear destination buffers at different disjoint addresses
    let read_specs = [
        (Address(0o001020000), 50u32),
        (Address(0o001035000), 120u32),
        (Address(0o001015000), 30u32),
        (Address(0o001050000), 120u32),
    ];

    for &(addr, words) in &read_specs {
        for w in 0..words {
            bus.write_word(addr + w, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        }
    }

    // Read back page 3 into read_specs
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 3));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 4));

    for (dap_idx, &(addr, words)) in read_specs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, words));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);

    // Verify all 320 words arrived at the non-contiguous destinations
    for (idx, &(addr, words)) in read_specs.iter().enumerate() {
        for w in 0..words {
            let expected_val = 0xAA00_0000 | ((idx as u32) << 16) | w;
            let actual = bus.read_word(addr + w).data();
            assert_eq!(
                actual, expected_val,
                "Mismatch in chunk {idx} at word {w}: expected {expected_val:#010X}, got {actual:#010X}"
            );
        }
    }
}

// ============================================================================
// Challenge 5: Non-contiguous guest buffers (40-bit tagged words)
// ============================================================================
#[test]
fn challenge_non_contiguous_variable_sized_buffers_40bit_tagged() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);

    // 3 disjoint regions summing to 256 tagged words (1 tagged page)
    let buf_specs = [
        (Address(0o001065000), 100u32),
        (Address(0o001062000), 56u32),
        (Address(0o001077000), 100u32),
    ];
    assert_eq!(100 + 56 + 100, WORDS_PER_PAGE_40);

    let cdrs = [CdrCode::Next, CdrCode::Nil, CdrCode::Jump];
    let dtps = [DataType::Fixnum, DataType::Symbol, DataType::List, DataType::SingleFloat];

    for (idx, &(addr, words)) in buf_specs.iter().enumerate() {
        for w in 0..words {
            let cdr = cdrs[(idx * 10 + w as usize) % cdrs.len()];
            let dtp = dtps[(idx * 10 + w as usize) % dtps.len()];
            let val = 0xBB00_0000 | ((idx as u32) << 16) | w;
            bus.write_word(addr + w, Word::new(cdr, dtp, val));
        }
    }

    // Write tagged page 4: op = 2 | 0x08 = 0x0A (cmd 2, tagged=1)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 2 | 0x08));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 4));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 3));

    for (dap_idx, &(addr, words)) in buf_specs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, words));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);

    // Read back tagged into new disjoint buffers
    let read_specs = [
        (Address(0o001020000), 100u32),
        (Address(0o001035000), 56u32),
        (Address(0o001050000), 100u32),
    ];

    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 1 | 0x08));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 4));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, 3));

    for (dap_idx, &(addr, words)) in read_specs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, words));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);

    for (idx, &(addr, words)) in read_specs.iter().enumerate() {
        for w in 0..words {
            let expected_cdr = cdrs[(idx * 10 + w as usize) % cdrs.len()];
            let expected_dtp = dtps[(idx * 10 + w as usize) % dtps.len()];
            let expected_val = 0xBB00_0000 | ((idx as u32) << 16) | w;

            let word = bus.read_word(addr + w);
            assert_eq!(word.cdr(), expected_cdr, "CDR mismatch in chunk {idx} word {w}");
            assert_eq!(word.tag(), expected_dtp, "DataType mismatch in chunk {idx} word {w}");
            assert_eq!(word.data(), expected_val, "Data mismatch in chunk {idx} word {w}");
        }
    }
}

// ============================================================================
// Challenge 6: DiskSignal preservation and back-to-back command completion
// ============================================================================
#[test]
fn challenge_disk_signal_concurrency_and_preservation() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd1_addr = Address(0o001055000);
    let cmd2_addr = Address(0o001057000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);

    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    // 6A: Seed existing concurrent signals:
    // Bit 0: COLD_LOAD_INPUT (0x01)
    // Bit 2: CONSOLE_INPUT (0x04)
    // Bit 6: NETWORK (0x40)
    // Bit 7: COMMAND (0x80)
    // Total = 0xC5
    let prior_signals = comm_area::signal::COLD_LOAD_INPUT
        | comm_area::signal::CONSOLE_INPUT
        | comm_area::signal::NETWORK
        | comm_area::signal::COMMAND;
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, prior_signals),
    );

    // Queue TWO commands back-to-back
    bus.write_word(cmd1_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Reset.opcode()));
    bus.write_word(cmd2_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Initialize.opcode()));

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd1_addr));
    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd2_addr));

    // Single poll() processes both commands
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd1_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd2_addr + 6).data(), DiskStatus::Won as u32);

    // Verify DiskSignal (bit 4, 0x10) was asserted AND prior signals were completely preserved
    let sigs = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    let expected_sigs = prior_signals | comm_area::signal::DISK;
    assert_eq!(
        sigs, expected_sigs,
        "HOST_TO_GUEST_SIGNALS must be {expected_sigs:#010X}, got {sigs:#010X} (prior signals dropped?)"
    );

    // 6B: Guest clears only the DISK signal bit
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, prior_signals),
    );

    // Queue a 3rd command
    let cmd3_addr = Address(0o001053000);
    bus.write_word(cmd3_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Reset.opcode()));
    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd3_addr));

    disk.poll(&mut bus);

    let sigs2 = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(
        sigs2, expected_sigs,
        "Second poll must re-assert DiskSignal while preserving concurrent signals"
    );

    // 6C: Poll with empty queue must NOT modify signals
    let random_sigs = 0x1234_5678;
    bus.write_word(
        comm_base + slot::HOST_TO_GUEST_SIGNALS,
        Word::new(CdrCode::Next, DataType::Fixnum, random_sigs),
    );
    disk.poll(&mut bus);
    let sigs3 = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_eq!(
        sigs3, random_sigs,
        "Empty poll must not touch HOST_TO_GUEST_SIGNALS"
    );
}

// ============================================================================
// Challenge 7: Status Queue Saturation and Command Loss
// ============================================================================
#[test]
fn challenge_status_queue_saturation_command_loss() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 10);

    // Status queue has capacity 32 (holds 31 items)
    // Fill status queue to capacity
    let dummy_cmd_base = 0o001050000u32;
    for i in 0..31 {
        let cmd_addr = Address(dummy_cmd_base + i * 0o20);
        bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Reset.opcode()));
        assert!(disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr)));
    }

    disk.poll(&mut bus);
    assert_eq!(disk.status_queue.filled(&bus), 31);
    assert_eq!(disk.status_queue.space(&bus), 0);

    // Now submit 32nd command when status queue is full
    let overflow_cmd = Address(dummy_cmd_base + 31 * 0o20);
    bus.write_word(overflow_cmd + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Reset.opcode()));
    assert!(disk.command_queue.put_word(&mut bus, to_emb_ptr(overflow_cmd)));

    disk.poll(&mut bus);

    // Check if the command was lost from status queue
    let queue_items = disk.status_queue.filled(&bus);
    println!("Status queue filled after overflow: {queue_items}");
    // The command was popped from command_queue, but could not fit in status_queue
    assert_eq!(disk.command_queue.filled(&bus), 0, "Command was removed from command_queue");
    assert_eq!(queue_items, 31, "Status queue could not hold the 32nd command");
}

// ============================================================================
// Challenge 8: Extreme multi-DAP commands (32 DAPs and 64 DAPs, memory & file)
// Stress-tests scatter-gather far beyond the original 16-DAP limit.
// ============================================================================
#[test]
fn challenge_extreme_multi_dap_32_and_64_scatter_gather() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);

    let mut disk = DiskChannel::new_memory(&mut bus, disk_addr, 0, 20);

    // ------------------------------------------------------------------------
    // Sub-test 8A: 32 DAPs, untagged 32-bit words (32 * 10 = 320 words = 1 page)
    // ------------------------------------------------------------------------
    const DAP_COUNT_32: usize = 32;
    const WORDS_PER_DAP_32: u32 = 10;
    let mut write_addrs_32 = Vec::new();
    let mut read_addrs_32 = Vec::new();

    for i in 0..DAP_COUNT_32 {
        write_addrs_32.push(Address(0o001100000 + (i as u32) * 0o40));
        read_addrs_32.push(Address(0o001200000 + (i as u32) * 0o40));
    }

    // Populate 32 disjoint write buffers with unique pattern
    for (dap_idx, &addr) in write_addrs_32.iter().enumerate() {
        for w in 0..WORDS_PER_DAP_32 {
            let val = ((dap_idx as u32 + 1) << 20) | (w + 1);
            bus.write_word(addr + w, Word::new(CdrCode::Next, DataType::Fixnum, val));
        }
    }

    // Write Page 2 using 32 DAPs
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Write.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 2)); // Page 2
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1)); // 1 page
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, DAP_COUNT_32 as u32));

    for (dap_idx, &addr) in write_addrs_32.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_DAP_32));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Verify all 32 DAPs were genuinely written to disk backing
    if let DiskBacking::Memory(ref mem) = disk.backing {
        let page2_off = (2 * FEP_PAGE_SIZE) as usize;
        for dap_idx in 0..DAP_COUNT_32 {
            let dap_off = page2_off + dap_idx * (WORDS_PER_DAP_32 as usize * 4);
            for w in 0..WORDS_PER_DAP_32 {
                let off = dap_off + (w as usize) * 4;
                let val = u32::from_be_bytes([mem[off], mem[off + 1], mem[off + 2], mem[off + 3]]);
                let expected = ((dap_idx as u32 + 1) << 20) | (w + 1);
                assert_eq!(
                    val, expected,
                    "Memory backing mismatch on Page 2 at DAP {dap_idx}, word {w}: expected {expected:#010X}, got {val:#010X}"
                );
            }
        }
    }

    // Read back Page 2 into 32 completely disjoint destination buffers
    for &addr in &read_addrs_32 {
        for w in 0..WORDS_PER_DAP_32 {
            bus.write_word(addr + w, Word::new(CdrCode::Next, DataType::Fixnum, 0));
        }
    }

    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, DAP_COUNT_32 as u32));

    for (dap_idx, &addr) in read_addrs_32.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_DAP_32));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    for (dap_idx, &addr) in read_addrs_32.iter().enumerate() {
        for w in 0..WORDS_PER_DAP_32 {
            let actual = bus.read_word(addr + w).data();
            let expected = ((dap_idx as u32 + 1) << 20) | (w + 1);
            assert_eq!(
                actual, expected,
                "Read-back mismatch on 32 DAPs at DAP {dap_idx}, word {w}: expected {expected:#010X}, got {actual:#010X}"
            );
        }
    }

    // ------------------------------------------------------------------------
    // Sub-test 8B: 32 DAPs, 40-bit tagged words (32 * 8 = 256 words = 1 page)
    // ------------------------------------------------------------------------
    const WORDS_PER_DAP_TAGGED: u32 = 8;
    let mut write_addrs_tagged = Vec::new();
    let mut read_addrs_tagged = Vec::new();

    for i in 0..DAP_COUNT_32 {
        write_addrs_tagged.push(Address(0o001300000 + (i as u32) * 0o40));
        read_addrs_tagged.push(Address(0o001400000 + (i as u32) * 0o40));
    }

    let cdrs = [CdrCode::Next, CdrCode::Nil, CdrCode::Jump];
    let dtps = [DataType::Fixnum, DataType::Symbol, DataType::List, DataType::SingleFloat, DataType::Locative];

    for (dap_idx, &addr) in write_addrs_tagged.iter().enumerate() {
        for w in 0..WORDS_PER_DAP_TAGGED {
            let cdr = cdrs[(dap_idx + w as usize) % cdrs.len()];
            let dtp = dtps[(dap_idx * 3 + w as usize) % dtps.len()];
            let val = ((dap_idx as u32 + 1) << 24) | 0x00FF_0000 | (w + 1);
            bus.write_word(addr + w, Word::new(cdr, dtp, val));
        }
    }

    // Write Page 4 in tagged mode (op = 2 | 0x08 = 0x0A)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 2 | 0x08));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 4));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, DAP_COUNT_32 as u32));

    for (dap_idx, &addr) in write_addrs_tagged.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_DAP_TAGGED));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Read back Page 4 in tagged mode (op = 1 | 0x08 = 0x09)
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, 1 | 0x08));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 4));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, DAP_COUNT_32 as u32));

    for (dap_idx, &addr) in read_addrs_tagged.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_DAP_TAGGED));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    for (dap_idx, &addr) in read_addrs_tagged.iter().enumerate() {
        for w in 0..WORDS_PER_DAP_TAGGED {
            let expected_cdr = cdrs[(dap_idx + w as usize) % cdrs.len()];
            let expected_dtp = dtps[(dap_idx * 3 + w as usize) % dtps.len()];
            let expected_val = ((dap_idx as u32 + 1) << 24) | 0x00FF_0000 | (w + 1);

            let word = bus.read_word(addr + w);
            assert_eq!(word.cdr(), expected_cdr, "Tagged CDR mismatch at DAP {dap_idx}, word {w}");
            assert_eq!(word.tag(), expected_dtp, "Tagged DataType mismatch at DAP {dap_idx}, word {w}");
            assert_eq!(word.data(), expected_val, "Tagged Data mismatch at DAP {dap_idx}, word {w}");
        }
    }

    // ------------------------------------------------------------------------
    // Sub-test 8C: Extreme 64 DAPs, 2 pages (64 * 10 = 640 words = 2 pages)
    // ------------------------------------------------------------------------
    const DAP_COUNT_64: usize = 64;
    let mut write_addrs_64 = Vec::new();
    let mut read_addrs_64 = Vec::new();

    for i in 0..DAP_COUNT_64 {
        write_addrs_64.push(Address(0o001500000 + (i as u32) * 0o40));
        read_addrs_64.push(Address(0o001600000 + (i as u32) * 0o40));
    }

    for (dap_idx, &addr) in write_addrs_64.iter().enumerate() {
        for w in 0..10 {
            let val = ((dap_idx as u32 + 1) << 16) | 0xABCD_0000 | (w + 1);
            bus.write_word(addr + w, Word::new(CdrCode::Next, DataType::Fixnum, val));
        }
    }

    // Write Pages 6 and 7 using 64 DAPs
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Write.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 6)); // Page 6
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 2)); // 2 pages
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, DAP_COUNT_64 as u32));

    for (dap_idx, &addr) in write_addrs_64.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 10));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Read back Pages 6 and 7 into 64 buffers
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 6));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, DAP_COUNT_64 as u32));

    for (dap_idx, &addr) in read_addrs_64.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, 10));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    for (dap_idx, &addr) in read_addrs_64.iter().enumerate() {
        for w in 0..10 {
            let actual = bus.read_word(addr + w).data();
            let expected = ((dap_idx as u32 + 1) << 16) | 0xABCD_0000 | (w + 1);
            assert_eq!(
                actual, expected,
                "64-DAP read mismatch at DAP {dap_idx}, word {w}: expected {expected:#010X}, got {actual:#010X}"
            );
        }
    }
}

// ============================================================================
// Challenge 9: Extreme 32-DAP streaming transfer with File backing
// ============================================================================
#[test]
fn challenge_extreme_32_dap_file_backing_stream() {
    let mut bus = SystemBus::new(RomImage::empty());
    let disk_addr = Address(0o001014000);
    let cmd_addr = Address(0o001057000);

    let temp_dir = std::env::temp_dir();
    let temp_file_path = temp_dir.join(format!("xl1200_test_disk_32dap_{}.img", std::process::id()));

    // Create a 10-page file (12800 bytes)
    {
        let mut f = std::fs::File::create(&temp_file_path).expect("Failed to create temp disk file");
        use std::io::Write;
        f.write_all(&vec![0u8; (10 * FEP_PAGE_SIZE) as usize]).expect("Failed to initialize temp disk file");
    }

    let mut disk = DiskChannel::new_file(&mut bus, disk_addr, 0, temp_file_path.clone())
        .expect("Failed to open file-backed DiskChannel");

    // 32 DAPs of 10 words each = 320 words = 1 page
    const DAP_COUNT: usize = 32;
    const WORDS_PER_DAP: u32 = 10;
    let mut write_addrs = Vec::new();
    let mut read_addrs = Vec::new();

    for i in 0..DAP_COUNT {
        write_addrs.push(Address(0o001100000 + (i as u32) * 0o40));
        read_addrs.push(Address(0o001200000 + (i as u32) * 0o40));
    }

    for (dap_idx, &addr) in write_addrs.iter().enumerate() {
        for w in 0..WORDS_PER_DAP {
            let val = 0x5500_0000 | ((dap_idx as u32 + 1) << 12) | w;
            bus.write_word(addr + w, Word::new(CdrCode::Next, DataType::Fixnum, val));
        }
    }

    // Write to page 1 via File backing with 32 DAPs
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Write.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, DAP_COUNT as u32));

    for (dap_idx, &addr) in write_addrs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_DAP));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    // Read back from page 1 into read_addrs with 32 DAPs
    bus.write_word(cmd_addr + 2, Word::new(CdrCode::Next, DataType::Fixnum, DiskCmd::Read.opcode()));
    bus.write_word(cmd_addr + 3, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 4, Word::new(CdrCode::Next, DataType::Fixnum, 1));
    bus.write_word(cmd_addr + 5, Word::new(CdrCode::Next, DataType::Fixnum, DAP_COUNT as u32));

    for (dap_idx, &addr) in read_addrs.iter().enumerate() {
        let dap_addr = cmd_addr + 8 + (dap_idx as u32) * 2;
        bus.write_word(dap_addr, Word::new(CdrCode::Next, DataType::Fixnum, to_emb_ptr(addr)));
        bus.write_word(dap_addr + 1, Word::new(CdrCode::Next, DataType::Fixnum, WORDS_PER_DAP));
    }

    disk.command_queue.put_word(&mut bus, to_emb_ptr(cmd_addr));
    disk.poll(&mut bus);

    assert_eq!(bus.read_word(cmd_addr + 6).data(), DiskStatus::Won as u32);
    assert_eq!(bus.read_word(cmd_addr + 7).data(), 0);

    for (dap_idx, &addr) in read_addrs.iter().enumerate() {
        for w in 0..WORDS_PER_DAP {
            let actual = bus.read_word(addr + w).data();
            let expected = 0x5500_0000 | ((dap_idx as u32 + 1) << 12) | w;
            assert_eq!(
                actual, expected,
                "File-backed 32-DAP read mismatch at DAP {dap_idx}, word {w}"
            );
        }
    }

    let _ = std::fs::remove_file(&temp_file_path);
}

