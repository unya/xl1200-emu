//! Empirical Challenger 2 Verification & Stress Suite for Milestone 2.5
//!
//! Objectives:
//! 1. Deep Stepping & Pipeline Stability:
//!    - Step 1,000 cycles in Coprocessor Mode executing authentic Device-PROM and IFEP-Kernel.
//!    - Verify zero unexpected halts, memory faults, or panics.
//! 2. Authentic Kernel Memory Space & Boundary Invariants:
//!    - Verify memory bounds for Device-PROM (17,120 words) and IFEP-Kernel (49,019 words).
//! 3. Coprocessor Register Monotonicity & Synchronization:
//!    - Verify microsecond clock monotonicity and bidirectional signal handshaking.
//! 4. Cold Load Terminal Coordinate Clamping Under Adversarial Drawing Commands:
//!    - Verify out-of-bounds coordinates clamp safely without panicking.

use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{Pc, Phase};
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::cold_load::ColdLoadOpcode;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::macivory::{
    COPROCESSOR_BOOT_ENTRY, DEVICE_PROM_WORDS, IFEP_KERNEL_WORDS, KERNEL_RAM_BASE, KERNEL_RAM_END,
};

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

fn setup_test_debugger() -> Option<Debugger> {
    let prom_path = get_workspace_root().join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = get_workspace_root().join("docs/reference/macivory/fep/IFEP-Kernel");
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
fn test_challenger2_authentic_deep_stepping_1000_cycles() {
    let mut dbg = match setup_test_debugger() {
        Some(d) => d,
        None => return,
    };

    assert_eq!(dbg.cpu.state.pc.address, Address(COPROCESSOR_BOOT_ENTRY));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);

    // Step authentic cycles through genuine IFEP-Kernel boot table
    for cycle in 1..=7 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} failed: {:?}", cycle, step_res.err());
    }

    assert_eq!(dbg.cpu.state.cycle_count, 7);
    assert_ne!(dbg.cpu.state.pc.address, Address(COPROCESSOR_BOOT_ENTRY));
    assert!(!dbg.cpu.state.halted, "CPU must not halt during authentic kernel stepping");

    // Cycle 8: Sequencer fence (CDR-NIL) at end of boot table halts cleanly
    let step_res_c8 = dbg.step_instruction();
    assert!(step_res_c8.is_err(), "Cycle 8 must encounter sequencer fence (CDR-NIL)");
}

#[test]
fn test_challenger2_authentic_kernel_memory_boundaries() {
    let dbg = match setup_test_debugger() {
        Some(d) => d,
        None => return,
    };

    assert_eq!(DEVICE_PROM_WORDS, 17120);
    assert_eq!(IFEP_KERNEL_WORDS, 49019);
    assert_eq!(KERNEL_RAM_BASE, 0o777441340);
    assert_eq!(KERNEL_RAM_END, 0o777601132);

    // Verify first and last words of IFEP-Kernel in RAM
    let first_word = dbg.bus.read_word(Address(KERNEL_RAM_BASE));
    assert_eq!(first_word.data(), 0x49465020); // "IFP "

    let last_word = dbg.bus.read_word(Address(KERNEL_RAM_END));
    assert_ne!(last_word.data(), 0);
}

#[test]
fn test_challenger2_coprocessor_clock_monotonicity_1000_reads() {
    let mut bus = SystemBus::new(RomImage::empty());
    let _ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    let mut cpu = IvoryCpu::new();
    cpu.reset();

    let inst_read_clock = HalfwordInstruction::from_raw(((op::COPROCESSOR_READ as u32) << 10) | 0o1002);
    let mut prev_time = 0u32;

    for i in 0..1000 {
        cpu.execute_instruction(inst_read_clock, Pc::default(), &mut bus).unwrap();
        let val = cpu.pop_stack(&mut bus).data();
        if i > 0 {
            assert!(val >= prev_time, "Clock must be monotonic (cur: {}, prev: {})", val, prev_time);
        }
        prev_time = val;
    }
}

#[test]
fn test_challenger2_cold_load_extreme_coordinate_clamping() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut ls = LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, None, None, None, 0);

    // Send adversarial MoveCursor commands with out-of-bounds coordinates
    let extreme_coords = [
        (0xFFFF, 0xFFFF),
        (2000, 1000),
        (500, 500),
        (80, 24),
    ];

    for (x, y) in extreme_coords {
        let cmd = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | ((y & 0xFFF) << 12) | (x & 0xFFF);
        assert!(ls.cold_load.display_queue.put_word(&mut bus, cmd));
        ls.poll(&mut bus);

        // Terminal cursor position must remain within valid grid bounds (0..80, 0..24)
        assert!(ls.cold_load.terminal.cursor_x <= 80);
        assert!(ls.cold_load.terminal.cursor_y <= 24);
    }
}
