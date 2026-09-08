use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::Phase;
use ivory_core::types::{DataType, Word};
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
    let kernel_path = ws.join("docs/reference/macivory/fep/IFEP-Kernel");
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

    println!("Initial PC: {:?}", dbg.cpu.state.pc);
    println!("Initial SP: {:?}", dbg.cpu.state.sp);
    println!("Initial TOS: {:?}", dbg.cpu.state.tos);

    for cycle in 0..25 {
        let pc = dbg.cpu.state.pc;
        let word = dbg.bus.read_word(pc.address);
        println!("Cycle {:>2}: PC={:?} word={:?}", cycle, pc, word);
        let res = dbg.step_instruction();
        println!("  -> Step result: {:?}, halted={}", res, dbg.cpu.state.halted);
        if res.is_err() || dbg.cpu.state.halted {
            break;
        }
    }
}
