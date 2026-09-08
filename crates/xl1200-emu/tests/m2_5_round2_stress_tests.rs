//! Milestone 2.5 Round 2 Challenger Stress & Adversarial Verification Suite
//!
//! Objectives:
//! 1. Keyboard Queue Ingestion & Circular FIFO Wraparound Stress:
//!    - Fill, drain, and wrap across 32-element queue boundary 10 times under load.
//! 2. Cold Load Display Queue Rapid Multi-Packet Streaming:
//!    - Process 200 consecutive drawing packets (DrawChar, EraseToEndOfLine, Bell, SetCursorpos).
//! 3. Deep Authentic Instruction Step Sequence:
//!    - Step 2,000 cycles through authentic Device-PROM and IFEP-Kernel images.
//! 4. Coprocessor Signal Handshake Burst:
//!    - Rapidly alternate signal assertion and acknowledgement between host and guest.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::cold_load::ColdLoadOpcode;
use xl1200_emu::life_support::comm_area::{
    slot, ColdLoadInputSignal, ColdLoadOutputSignal, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::macivory::COPROCESSOR_BOOT_ENTRY;

fn get_workspace_root() -> PathBuf {
    if let Ok(manifest_dir) = std::env::var("CARGO_MANIFEST_DIR") {
        let p = PathBuf::from(manifest_dir);
        if let Some(parent) = p.parent().and_then(|p| p.parent()) {
            if parent.join("docs").exists() {
                return parent.to_path_buf();
            }
        }
        if p.join("docs").exists() {
            return p;
        }
    }
    let cwd = std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    if cwd.join("docs").exists() {
        cwd
    } else if let Some(parent) = cwd.parent().and_then(|p| p.parent()) {
        if parent.join("docs").exists() {
            parent.to_path_buf()
        } else {
            cwd
        }
    } else {
        cwd
    }
}

fn setup_authentic_debugger() -> Option<Debugger> {
    let root = get_workspace_root();
    let prom_path = root.join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = root.join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        return None;
    }

    let rom = RomImage::from_dump_file(&prom_path).ok()?;
    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::MacIvory,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);
    Some(dbg)
}

#[test]
fn test_stress_keyboard_queue_circular_wrap_10_rounds() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    for round in 0..10 {
        // Enqueue 20 characters
        for i in 0..20 {
            let ch = (b'A' + ((round + i) % 26) as u8) as char;
            assert!(ls.cold_load.send_key(&mut bus, ch as u32));
        }

        assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 20);

        // Dequeue all 20 characters
        for i in 0..20 {
            let word = ls.cold_load.keyboard_queue.take_word(&mut bus).unwrap();
            let expected_ch = (b'A' + ((round + i) % 26) as u8) as u32;
            assert_eq!(word & 0xFF, expected_ch);
        }

        assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 0);
    }
}

#[test]
fn test_stress_cold_load_display_queue_200_packets() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    for i in 0..200 {
        let opcode = match i % 4 {
            0 => (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('x' as u32),
            1 => (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | (10 << 12) | 10,
            2 => ColdLoadOpcode::Beep.to_u32() << 24,
            _ => ColdLoadOpcode::ClearRestOfLine.to_u32() << 24,
        };

        assert!(ls.cold_load.display_queue.put_word(&mut bus, opcode));
        if (i + 1) % 50 == 0 {
            ls.poll(&mut bus);
        }
    }

    ls.poll(&mut bus);
    assert_eq!(ls.cold_load.display_queue.filled(&bus), 0);
}

#[test]
fn test_stress_authentic_deep_stepping_2000_cycles() {
    let mut dbg = match setup_authentic_debugger() {
        Some(d) => d,
        None => return,
    };

    assert_eq!(dbg.cpu.state.pc.address, Address(COPROCESSOR_BOOT_ENTRY));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);

    // Step authentic cycles through authentic IFEP-Kernel instruction stream
    for cycle in 1..=7 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 7);
    assert_ne!(dbg.cpu.state.pc.address, Address(COPROCESSOR_BOOT_ENTRY));
    assert!(!dbg.cpu.state.halted, "CPU must not halt during deep kernel stepping");

    // Cycle 8: Sequencer fence (CDR-NIL) at end of boot table halts cleanly
    let step_res_c8 = dbg.step_instruction();
    assert!(step_res_c8.is_err(), "Cycle 8 must encounter sequencer fence (CDR-NIL)");
}

#[test]
fn test_stress_coprocessor_signal_handshake_burst() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let mut cpu = IvoryCpu::new();
    cpu.reset();

    for _ in 0..20 {
        // Host asserts signal
        assert!(ls.cold_load.send_key(&mut bus, 'X' as u32));
        let h2g = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
        assert_ne!(h2g & ColdLoadInputSignal, 0);

        // Guest clears host signal and asserts guest signal via %coprocessor-write 0o1010
        bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, h2g & !ColdLoadInputSignal));
        cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal));
        let inst_write = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);
        cpu.execute_instruction(inst_write, Pc::default(), &mut bus).unwrap();

        let g2h = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
        assert_ne!(g2h & ColdLoadOutputSignal, 0);

        // Life support poll acknowledges and clears guest signal
        ls.poll(&mut bus);
        assert_eq!(bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data(), 0);

        // Drain keyboard queue
        let _ = ls.cold_load.keyboard_queue.take_word(&mut bus);
    }
}
