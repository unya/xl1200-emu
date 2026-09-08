//! Milestone 2.5 Challenger Adversarial Verification Suite
//!
//! Target: Symbolics Ivory CPU Coprocessor Mode & Life Support (MacIvory / UX1200)
//! Enforcing strict authentic ROM & Kernel execution without synthetic guest mock code.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::comm_area::{
    slot, ColdLoadInputSignal, ColdLoadOutputSignal, EMB_COMM_AREA_ADDRESS,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::macivory::{COPROCESSOR_BOOT_ENTRY, DEVICE_PROM_WORDS};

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
fn test_challenger_authentic_reset_vector_resolution() {
    let dbg = match setup_authentic_debugger() {
        Some(d) => d,
        None => return,
    };

    // Device-PROM reset vector points directly to IFEP-Kernel entry point
    assert_eq!(dbg.cpu.state.pc.address, Address(COPROCESSOR_BOOT_ENTRY));
    assert_eq!(dbg.bus.rom.word_count(), DEVICE_PROM_WORDS as usize);

    // Verify reset vector word in Device-PROM
    let reset_word = dbg.bus.read_word(Address::RESET_PC);
    assert_eq!(reset_word.tag(), DataType::CompiledFunction);
    assert_eq!(reset_word.data() & 0x7_FFFF, 0xd13b);
}

#[test]
fn test_challenger_authentic_kernel_stepping_cycles() {
    let mut dbg = match setup_authentic_debugger() {
        Some(d) => d,
        None => return,
    };

    let start_pc = dbg.cpu.state.pc.address;

    // Step authentic cycles through genuine IFEP-Kernel instruction stream
    for cycle in 1..=7 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 7);
    assert_ne!(dbg.cpu.state.pc.address, start_pc, "PC must have advanced");
    assert!(!dbg.cpu.state.halted, "CPU must not halt during kernel execution");

    // Cycle 8: Sequencer fence (CDR-NIL) at end of boot table halts cleanly
    let step_res_c8 = dbg.step_instruction();
    assert!(step_res_c8.is_err(), "Cycle 8 must encounter sequencer fence (CDR-NIL)");
}

#[test]
fn test_challenger_keyboard_queue_overflow_and_wrap_boundary() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    // Keyboard queue has capacity 31 (size 32)
    let initial_filled = ls.cold_load.keyboard_queue.filled(&bus);
    assert_eq!(initial_filled, 0);

    // Send 25 characters rapidly
    for i in 0..25 {
        let ch = (b'A' + (i % 26)) as char;
        assert!(ls.cold_load.send_key(&mut bus, ch as u32));
    }

    assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 25);

    // Verify signal is asserted
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    let h2g = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(h2g & ColdLoadInputSignal, 0);

    // Fill remaining 6 slots to capacity 31
    for i in 25..31 {
        let ch = (b'A' + (i % 26)) as char;
        assert!(ls.cold_load.send_key(&mut bus, ch as u32));
    }
    assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 31);

    // Next key must be rejected due to queue full
    assert!(!ls.cold_load.send_key(&mut bus, 'Z' as u32));
}

#[test]
fn test_challenger_display_stream_boundary_and_scrolling() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    // Write 50 lines, polling periodically to drain queue and scroll terminal
    for line in 0..50 {
        let msg = format!("Log line {:03}\n", line);
        for b in msg.bytes() {
            let cmd = (xl1200_emu::life_support::cold_load::ColdLoadOpcode::DrawChar.to_u32() << 24) | (b as u32);
            assert!(ls.cold_load.display_queue.put_word(&mut bus, cmd));
        }
        ls.poll(&mut bus);
    }

    let term = &ls.cold_load.terminal;
    let screen = term.screen_text();
    // Most recent lines should be visible after scrolling
    assert!(screen.contains("Log line 049"));
    assert!(screen.contains("Log line 048"));
}

#[test]
fn test_challenger_coprocessor_signal_handshake() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);

    let mut cpu = IvoryCpu::new();
    cpu.reset();

    // Guest writes signal 0o1010
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, ColdLoadOutputSignal));
    let inst_write = HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010);
    cpu.execute_instruction(inst_write, ivory_core::cpu::Pc::default(), &mut bus).unwrap();

    let g2h = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_ne!(g2h & ColdLoadOutputSignal, 0);

    ls.poll(&mut bus);
    let g2h_after = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
    assert_eq!(g2h_after, 0, "Life support poll must acknowledge and clear signals");
}
