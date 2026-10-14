use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{CpuState, Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};
use xl1200_emu::registers::{reg, InternalRegisters};
use xl1200_emu::subprimitives::FrameSubprimitives;

fn get_workspace_root() -> PathBuf {
    let manifest_dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    manifest_dir
        .parent()
        .and_then(|p| p.parent())
        .map(|p| p.to_path_buf())
        .unwrap_or(manifest_dir)
}

#[test]
fn test_ux1200_reset_vector_harmonized_resolution() {
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = ws.join("genera-original/sys.sct/ifep/i328-kernel.fep.~44~");
    if !prom_path.exists() || !kernel_path.exists() {
        eprintln!("Skipping: authentic firmware files missing");
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).expect("load solstice prom");
    let mut bus = SystemBus::new(rom);

    // Verify raw reset vector word in PROM
    let reset_word = bus.read_word(Address::RESET_PC);
    assert_eq!(reset_word.tag(), DataType::CompiledFunction);
    assert_eq!(reset_word.data() & 0x7_FFFF, 0x8e40); // 36,416 words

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

    // Initial PC must strictly be BOOT_ROM_START + 0x8e40 = 0o777507100 (single offset)
    let initial_pc = dbg.cpu.state.pc;
    assert_eq!(initial_pc.address, Address(0o777507100), "Initial PC must resolve without double PROM offset");
    assert_eq!(initial_pc.phase, Phase::Even);
    assert_eq!(dbg.cpu.state.cycle_count, 0);
    assert!(!dbg.cpu.state.halted);

    let initial_sp = dbg.cpu.state.sp;
    let initial_fp = dbg.cpu.state.fp;

    // Step 25 cycles cleanly past cycle 20 boundary
    for cycle in 1..=25 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "Cycle {} execution failed: {:?}", cycle, step_res.err());
        assert!(!dbg.cpu.state.halted, "CPU must not halt at cycle {}", cycle);
        assert_eq!(dbg.cpu.state.cycle_count, cycle as u64);
    }

    assert_eq!(dbg.cpu.state.cycle_count, 25);
    assert!(!dbg.cpu.state.halted, "CPU must step cleanly past cycle 20 without halting");
    assert_ne!(dbg.cpu.state.pc, initial_pc, "PC must have advanced authentically");
    assert!(dbg.cpu.state.sp != initial_sp, "Stack pointer must mutate authentically during execution");
    assert!(dbg.cpu.state.fp > initial_fp, "Frame pointer must advance authentically when entering function frame");

    // Cold-load console readiness
    if let Some(ls) = &dbg.life_support {
        assert_eq!(ls.personality, HostPersonality::UX1200);
        assert!(!ls.cold_load.has_prompt("FEP> "), "No fake injected prompt");
    }
}

#[test]
fn test_macivory_reset_vector_unswapped_alignment() {
    let ws = get_workspace_root();
    let prom_path = ws.join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = ws.join("docs/reference/macivory/fep/IFEP-Kernel");
    if !prom_path.exists() || !kernel_path.exists() {
        eprintln!("Skipping: authentic firmware files missing");
        return;
    }

    let rom = RomImage::from_dump_file(&prom_path).expect("load macivory prom");
    let mut bus = SystemBus::new(rom);

    // Raw reset vector in Device-PROM: 0x00f8d13b (53,563 words)
    let reset_word = bus.read_word(Address::RESET_PC);
    assert_eq!(reset_word.tag(), DataType::CompiledFunction);
    assert_eq!(reset_word.data() & 0x7_FFFF, 0xd13b);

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

    // Initial PC: BOOT_ROM_START + 0xd13b = 0o777550473
    let initial_pc = dbg.cpu.state.pc;
    assert_eq!(initial_pc.address, Address(0o777550473));
    assert_eq!(initial_pc.phase, Phase::Even);
    assert_eq!(dbg.cpu.state.cycle_count, 0);
    assert!(!dbg.cpu.state.halted);

    let initial_sp = dbg.cpu.state.sp;

    // Step 13 cycles cleanly through initial IFEP-Kernel boot routine
    for cycle in 1..=13 {
        let step_res = dbg.step_instruction();
        assert!(step_res.is_ok(), "MacIvory cycle {} failed: {:?}", cycle, step_res.err());
        assert!(!dbg.cpu.state.halted, "MacIvory must not halt during valid cycles");
    }

    assert_eq!(dbg.cpu.state.cycle_count, 13);
    assert!(dbg.cpu.state.sp > initial_sp, "Stack pointer must advance during literal pushes");
}

#[test]
fn test_start_call_symbol_unbound_escape_trap() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut state = CpuState::new();
    let mut registers = InternalRegisters::default();

    let sym_addr = Address(0x0002_0000);
    let ret_pc = Pc::new(Address(0x0001_0000), Phase::Even);

    // Set symbol header and unbound function cell at sym_addr + 2 (DataType::Null)
    bus.write_word(sym_addr, Word::new(CdrCode::Next, DataType::HeaderI, 0x10));
    bus.write_word(sym_addr + 1, Word::new(CdrCode::Next, DataType::String, 0x0002_1000));
    bus.write_word(sym_addr + 2, Word::new(CdrCode::Next, DataType::Null, 0x0000_0000));

    // Install a mock trap handler at %INTERPRETER-FUNCTION-VECTOR + 0 (Null tag)
    let trap_base = 0xF804_0000u32;
    let trap_vma = trap_base + 0o4400 + 0; // %INTERPRETER-FUNCTION-VECTOR + DTP-NULL
    let trap_pma = FrameSubprimitives::resolve_target_address(trap_vma);
    let handler_addr = Address(0x0003_0000);
    bus.write_word(trap_pma, Word::new(CdrCode::Next, DataType::EvenPc, handler_addr.as_u32()));

    let sym_word = Word::new(CdrCode::Next, DataType::Symbol, sym_addr.as_u32());
    let initial_sp = state.sp;

    let res = FrameSubprimitives::start_call(
        &mut state,
        &mut registers,
        &mut bus,
        sym_word,
        ret_pc,
        false,
    );

    assert!(res.is_ok(), "StartCall on unbound symbol must dispatch escape trap without error");

    // Frame must be pushed with extra argument
    assert_eq!(state.sp, initial_sp + 3); // Saved continuation, saved control, extra arg
    assert!((state.control & (1 << 22)) != 0, "cr.call_started must be asserted");
    assert!((state.control & (1 << 8)) != 0, "cr.extra_argument must be asserted");

    // Extra arg must be the unbound function cell
    assert_eq!(state.tos.tag(), DataType::Null);

    // CONTINUATION register must hold trap handler address
    let cont = registers.read(reg::CONTINUATION).expect("CONTINUATION register");
    assert_eq!(cont.tag(), DataType::EvenPc);
    assert_eq!(cont.data(), handler_addr.as_u32());
}

#[test]
fn test_start_call_symbol_compiled_function() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut state = CpuState::new();
    let mut registers = InternalRegisters::default();

    let sym_addr = Address(0x0002_0000);
    let fn_addr = Address(0x0005_0000);
    let ret_pc = Pc::new(Address(0x0001_0000), Phase::Even);

    // Set symbol header and bound function cell at sym_addr + 2
    bus.write_word(sym_addr, Word::new(CdrCode::Next, DataType::HeaderI, 0x10));
    bus.write_word(sym_addr + 1, Word::new(CdrCode::Next, DataType::String, 0x0002_1000));
    bus.write_word(sym_addr + 2, Word::new(CdrCode::Next, DataType::CompiledFunction, fn_addr.as_u32()));

    let sym_word = Word::new(CdrCode::Next, DataType::Symbol, sym_addr.as_u32());
    let initial_sp = state.sp;

    let res = FrameSubprimitives::start_call(
        &mut state,
        &mut registers,
        &mut bus,
        sym_word,
        ret_pc,
        false,
    );

    assert!(res.is_ok(), "StartCall on bound symbol must succeed");

    // Frame pushed without extra arg
    assert_eq!(state.sp, initial_sp + 2); // Saved continuation, saved control
    assert!((state.control & (1 << 22)) != 0, "cr.call_started must be asserted");
    assert!((state.control & (1 << 8)) == 0, "cr.extra_argument must NOT be asserted");

    // CONTINUATION register must hold compiled function entry
    let cont = registers.read(reg::CONTINUATION).expect("CONTINUATION register");
    assert_eq!(cont.tag(), DataType::EvenPc);
    assert_eq!(cont.data(), fn_addr.as_u32());
}
#[test]
fn test_ux1200_trap_vector_uninitialized_graceful_halt() {
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = ws.join("genera-original/sys.sct/ifep/i328-kernel.fep.~44~");
    if !prom_path.exists() || !kernel_path.exists() {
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

    for cycle in 1..=27 {
        let res = dbg.step_instruction();
        assert!(res.is_ok(), "Cycle {} failed unexpectedly: {:?}", cycle, res.err());
        assert!(!dbg.cpu.state.halted, "CPU halted prematurely at cycle {}", cycle);
    }

    assert_eq!(dbg.cpu.state.cycle_count, 27);

    // Cycle 28 encounters uninitialized trap vector and halts cleanly
    let res_28 = dbg.step_instruction();
    assert!(res_28.is_err(), "Cycle 28 should fail due to uninitialized trap vector");
    assert!(dbg.cpu.state.halted, "CPU must be marked halted when uninitialized trap vector is hit");
}
