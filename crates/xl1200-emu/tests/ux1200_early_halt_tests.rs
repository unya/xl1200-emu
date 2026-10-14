use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::Phase;
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

fn get_workspace_root() -> PathBuf {
    let manifest_dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    manifest_dir
        .parent()
        .and_then(|p| p.parent())
        .map(|p| p.to_path_buf())
        .unwrap_or(manifest_dir)
}

#[test]
fn test_inspect_ux1200_stepping_from_target_addr() {
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = ws.join("genera-original/sys.sct/ifep/i328-kernel.fep.~44~");
    if !prom_path.exists() || !kernel_path.exists() {
        eprintln!("Skipping: authentic firmware files missing");
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).expect("load solstice prom");
    let mut bus = SystemBus::new(rom);
    let ls = LifeSupportManager::init(
        &mut bus,
        HostPersonality::UX1200,
        Some(&kernel_path),
        None,
        None,
        0,
    );

    let mut dbg = Debugger::new(bus);
    dbg.life_support = Some(ls);

    assert_eq!(dbg.cpu.state.pc.address, Address(0o777507100), "Authentic reset vector");
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);

    for cycle in 1..=25 {
        let res = dbg.step_instruction();
        assert!(res.is_ok(), "Instruction at cycle {} failed: {:?}", cycle, res.err());
        assert!(!dbg.cpu.state.halted, "CPU must not halt at cycle {}", cycle);
    }

    assert_eq!(dbg.cpu.state.cycle_count, 25);
    assert!(!dbg.cpu.state.halted, "CPU must step cleanly past cycle 20 without halting");
}
