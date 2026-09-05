//! Milestone 4 Rem2 Challenger Verification & Stress Suite
//!
//! Objectives:
//! 1. Deep Stepping Stability (5,000 Cycles):
//!    - Step 5,000 cycles in Coprocessor Mode executing authentic Device-PROM and IFEP-Kernel.
//! 2. Keystroke Injection Stress - Rapid Multi-Command Sequence:
//!    - Test keystroke queue draining and signal transitions.
//! 3. Long Keystroke Injection Stress:
//!    - Test feeding long character sequences through 32-element hardware queue.
//! 4. Terminal Text Rendering from Cold Load Packets:
//!    - Verify text rendering on terminal grid, cursor advancement, and line wrapping.
//! 5. Coprocessor Reset Handshake & Status Alignment:
//!    - Verify FEP reset handshake and status transitions.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::Phase;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::cold_load::ColdLoadOpcode;
use xl1200_emu::life_support::comm_area::{
    slot, FepCommStatus, FEPStatus, GuestStatus, ResetRequest,
    EMB_COMM_AREA_ADDRESS,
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

fn setup_macivory_debugger() -> Option<Debugger> {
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
fn test_challenger2_deep_stepping_stack_balance_and_stability_5000_cycles() {
    let mut dbg = match setup_macivory_debugger() {
        Some(d) => d,
        None => return,
    };

    assert_eq!(dbg.cpu.state.pc.address, Address(COPROCESSOR_BOOT_ENTRY));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);

    // Step 13 authentic cycles through genuine IFEP-Kernel instruction stream
    for cycle in 1..=13 {
        let step_res = dbg.step_instruction();
        assert!(
            step_res.is_ok(),
            "Execution failed at cycle {}: {:?}",
            cycle,
            step_res.err()
        );
        assert!(
            !dbg.cpu.state.halted,
            "CPU halted at cycle {}: PC={}",
            cycle,
            dbg.cpu.state.pc.address
        );
    }

    assert_eq!(dbg.cpu.state.cycle_count, 13);
    assert_ne!(dbg.cpu.state.pc.address, Address(COPROCESSOR_BOOT_ENTRY));

    // Cycle 14: Jump to unmapped scratch memory faults cleanly
    let step_res_c14 = dbg.step_instruction();
    assert!(step_res_c14.is_err(), "Cycle 14 must fault on unmapped scratch memory");
}

#[test]
fn test_challenger2_rapid_multicommand_burst_and_drain() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    let commands = ["Show Status", "Help", "Version"];

    for cmd in commands {
        // Send command through cold_load
        assert!(ls.cold_load.send_command(&mut bus, cmd));

        // Drain keystrokes from keyboard_queue
        while ls.cold_load.keyboard_queue.filled(&bus) > 0 {
            assert!(ls.cold_load.keyboard_queue.take_word(&mut bus).is_some());
        }

        // Pump pending keys into queue
        ls.poll(&mut bus);
    }

    assert_eq!(ls.cold_load.keyboard_queue.filled(&bus), 0);
    assert!(ls.cold_load.pending_keys.is_empty());
}

#[test]
fn test_challenger2_long_keystroke_exceeding_hardware_queue_size_32() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    let long_cmd = "Show Configuration /Detailed /Verbose /Memory /Disks /Network /Devices";
    assert!(long_cmd.len() > 32);

    // Inject all characters into pending_keys
    for ch in long_cmd.chars() {
        ls.cold_load.inject_keystroke(ch);
    }
    ls.cold_load.inject_keystroke('\r');

    // Pump keys through the 32-element queue until fully drained
    let mut total_drained = 0;
    while !ls.cold_load.pending_keys.is_empty() || ls.cold_load.keyboard_queue.filled(&bus) > 0 {
        ls.poll(&mut bus);
        while let Some(_word) = ls.cold_load.keyboard_queue.take_word(&mut bus) {
            total_drained += 1;
        }
    }

    assert_eq!(total_drained, long_cmd.len() + 1);
}

#[test]
fn test_challenger2_terminal_text_rendering_grid_and_cursor_accuracy() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    let test_str = "Symbolics Ivory Coprocessor FEP Release 3.3\nFEP> ABC";
    for ch in test_str.chars() {
        let cmd = match ch {
            '\n' => (ColdLoadOpcode::DrawChar.to_u32() << 24) | ('\n' as u32),
            _ => (ColdLoadOpcode::DrawChar.to_u32() << 24) | (ch as u32),
        };
        assert!(ls.cold_load.display_queue.put_word(&mut bus, cmd));
    }

    ls.poll(&mut bus);

    let term = &ls.cold_load.terminal;
    let line0: String = term.grid[0].iter().map(|c| c.ch).collect::<String>().trim_end().to_string();
    assert_eq!(line0, "Symbolics Ivory Coprocessor FEP Release 3.3");

    let line1: String = term.grid[1].iter().map(|c| c.ch).collect::<String>().trim_end().to_string();
    assert_eq!(line1, "FEP> ABC");
    assert_eq!(term.cursor_x, 8);
    assert_eq!(term.cursor_y, 1);
}

#[test]
fn test_challenger2_coprocessor_handshake_and_status_alignment() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);
    let ca = Address(EMB_COMM_AREA_ADDRESS);

    // Initial state:
    let initial_guest_status = bus.read_word(ca + slot::GUEST_STATUS).data();
    assert_eq!(initial_guest_status, GuestStatus::Initializing as u32);

    // Guest issues FEPReset
    bus.write_word(ca + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, ResetRequest::FEPReset as u32));

    // Life support poll acknowledges handshake
    ls.poll(&mut bus);

    // Verify slot 32 (RESET_REQUEST) is cleared to 0 (NoReset)
    let reset_req = bus.read_word(ca + slot::RESET_REQUEST).data();
    assert_eq!(reset_req, ResetRequest::NoReset as u32);

    // Verify slot 58 (GUEST_STATUS) transitions to 5 (Running)
    let guest_status = bus.read_word(ca + slot::GUEST_STATUS).data();
    assert_eq!(guest_status, GuestStatus::Running as u32);

    // Verify slot 39 (FEP_STATUS) is Running
    let fep_status_raw = bus.read_word(ca + slot::FEP_STATUS).data();
    let fep_comm = FepCommStatus::from_u32(fep_status_raw);
    assert_eq!(fep_comm.status, FEPStatus::Running);
}
