use std::path::PathBuf;
use ivory_core::address::Address;
use ivory_core::cpu::{CpuState, Pc, Phase};
use xl1200_emu::cpu::IvoryCpu;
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

/// 1. EMPIRICAL CHECK: UX1200 stepping cycles 0 to 25+ without sequencer faults or Null fetches.
#[test]
fn test_adversarial_ux1200_cycle_0_to_25_progression() {
    let ws = get_workspace_root();
    let prom_path = ws.join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    let kernel_path = ws.join("genera-original/sys.sct/ifep/i328-kernel.fep.~44~");
    assert!(prom_path.exists(), "solstice-device.prom must exist");
    assert!(kernel_path.exists(), "i328-kernel.fep.~44~ must exist");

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

    // Initial PC must strictly be 0o777507100 (BOOT_ROM_START + 0x8e40)
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777507100));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert_eq!(dbg.cpu.state.cycle_count, 0);
    assert!(!dbg.cpu.state.halted);

    // Step through cycles 1 to 25
    for cycle in 1..=25 {
        let pc_before = dbg.cpu.state.pc;
        let word_at_pc = dbg.bus.read_word(pc_before.address);
        assert_ne!(
            word_at_pc.tag(),
            DataType::Null,
            "Cycle {}: Instruction fetch must not be DataType::Null at {:?}",
            cycle,
            pc_before
        );

        let step_res = dbg.step_instruction();
        assert!(
            step_res.is_ok(),
            "Cycle {} failed: {:?}",
            cycle,
            step_res.err()
        );
        assert!(
            !dbg.cpu.state.halted,
            "Cycle {}: CPU must not halt prematurely",
            cycle
        );
        assert_eq!(dbg.cpu.state.cycle_count, cycle as u64);
    }

    assert_eq!(dbg.cpu.state.cycle_count, 25);
    assert!(!dbg.cpu.state.halted);
}

/// 2. EMPIRICAL CHECK: MacIvory initial PC evaluates to 0o777550473 and steps cleanly.
#[test]
fn test_adversarial_macivory_initial_pc_and_progression() {
    let ws = get_workspace_root();
    let prom_path = ws.join("docs/reference/macivory/fep/Device-PROM");
    let kernel_path = ws.join("docs/reference/macivory/fep/IFEP-Kernel");
    assert!(prom_path.exists(), "Device-PROM must exist");
    assert!(kernel_path.exists(), "IFEP-Kernel must exist");

    let rom = RomImage::from_dump_file(&prom_path).expect("load macivory prom");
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

    // Initial PC: BOOT_ROM_START + 0xd13b = 0o777550473
    assert_eq!(dbg.cpu.state.pc.address, Address(0o777550473));
    assert_eq!(dbg.cpu.state.pc.phase, Phase::Even);
    assert_eq!(dbg.cpu.state.cycle_count, 0);
    assert!(!dbg.cpu.state.halted);

    // Step cycles 1..13
    for cycle in 1..=13 {
        let step_res = dbg.step_instruction();
        assert!(
            step_res.is_ok(),
            "MacIvory cycle {} failed: {:?}",
            cycle,
            step_res.err()
        );
        assert!(!dbg.cpu.state.halted, "MacIvory must not halt at cycle {}", cycle);
    }

    assert_eq!(dbg.cpu.state.cycle_count, 13);
}

/// 3. EDGE CASE TESTING: Reset vector dispatch variations.
#[test]
fn test_adversarial_reset_vector_edge_cases() {
    // 3a. Reset vector with DataType::EvenPc
    {
        let mut bus = SystemBus::new(RomImage::empty());
        let entry_word = Word::new(CdrCode::Next, DataType::EvenPc, 0x00f81234);
        bus.write_word_ram(Address::RESET_PC, entry_word);

        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);

        // Does cpu.reset_with_bus support EvenPc reset vectors?
        // Let's observe actual behavior:
        println!("EvenPc reset vector result: PC={:?}", cpu.state.pc);
    }

    // 3b. Reset vector with DataType::OddPc
    {
        let mut bus = SystemBus::new(RomImage::empty());
        let entry_word = Word::new(CdrCode::Next, DataType::OddPc, 0x00f81234);
        bus.write_word_ram(Address::RESET_PC, entry_word);

        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);

        println!("OddPc reset vector result: PC={:?}", cpu.state.pc);
    }

    // 3c. Reset vector with non-callable data type (Fixnum)
    {
        let mut bus = SystemBus::new(RomImage::empty());
        let entry_word = Word::new(CdrCode::Next, DataType::Fixnum, 0x12345678);
        bus.write_word_ram(Address::RESET_PC, entry_word);

        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);

        // When reset vector is non-callable, must fall back to Pc::RESET (0o777400100:even)
        assert_eq!(cpu.state.pc, Pc::RESET);
    }

    // 3d. Boot ROM with different sizes
    // Size 0 (empty):
    {
        let bus = SystemBus::new(RomImage::empty());
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);
        assert_eq!(cpu.state.pc, Pc::RESET);
    }

    // Physical EPROM size (26,214 words): byte-swapping applied
    {
        let mut eprom_bytes = vec![0u8; 26214 * 5];
        let word_offset = 0o100 * 5;
        eprom_bytes[word_offset] = 0x00;
        eprom_bytes[word_offset + 1] = 0xf8;
        eprom_bytes[word_offset + 2] = (CdrCode::Next.as_bits() << 6) | (DataType::CompiledFunction.as_bits() & 0x3F);
        eprom_bytes[word_offset + 3] = 0x62;
        eprom_bytes[word_offset + 4] = 0x2b;
        let eprom_rom = RomImage::from_bytes(eprom_bytes).unwrap();
        let eprom_bus = SystemBus::new(eprom_rom);
        let mut eprom_cpu = IvoryCpu::new();
        eprom_cpu.reset_with_bus(&eprom_bus);
        // Swapped 0x622b -> 0x2b62
        assert_eq!(eprom_cpu.state.pc.address, Address::BOOT_ROM_START + 0x2b62);
    }

    // Non-26214 size (e.g. 18,464 words): NO byte-swapping
    {
        let mut rom_bytes = vec![0u8; 18464 * 5];
        let word_offset = 0o100 * 5;
        rom_bytes[word_offset] = 0x00;
        rom_bytes[word_offset + 1] = 0xf8;
        rom_bytes[word_offset + 2] = (CdrCode::Next.as_bits() << 6) | (DataType::CompiledFunction.as_bits() & 0x3F);
        rom_bytes[word_offset + 3] = 0x8e;
        rom_bytes[word_offset + 4] = 0x40;
        let rom = RomImage::from_bytes(rom_bytes).unwrap();
        let bus = SystemBus::new(rom);
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);
        // Unswapped 0x8e40 used directly
        assert_eq!(cpu.state.pc.address, Address::BOOT_ROM_START + 0x8e40);
    }
}

/// 4. ADVERSARIAL CHECK: FrameSubprimitives::start_call behavior on unbound symbol
///    when trap vectors are uninitialized.
#[test]
fn test_adversarial_start_call_unbound_symbol_uninitialized_trap_vector() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut state = CpuState::new();
    let mut registers = InternalRegisters::default();

    let sym_addr = Address(0x0002_0000);
    let ret_pc = Pc::new(Address(0x0001_0000), Phase::Even);

    // Unbound symbol: function cell at sym_addr + 2 has DataType::Null
    bus.write_word(sym_addr, Word::new(CdrCode::Next, DataType::HeaderI, 0x10));
    bus.write_word(sym_addr + 1, Word::new(CdrCode::Next, DataType::String, 0x0002_1000));
    bus.write_word(sym_addr + 2, Word::new(CdrCode::Next, DataType::Null, 0x0000_0000));

    // Notice: NO trap vector is installed in memory! Memory at 0xF804_0000 is all DataType::Null!
    let sym_word = Word::new(CdrCode::Next, DataType::Symbol, sym_addr.as_u32());

    let initial_sp = state.sp;
    let initial_control = state.control;
    let initial_cont = registers.read(reg::CONTINUATION);

    let res = FrameSubprimitives::start_call(
        &mut state,
        &mut registers,
        &mut bus,
        sym_word,
        ret_pc,
        false,
    );

    assert!(res.is_err(), "StartCall on unbound symbol with uninitialized trap vector must return Err");
    assert_eq!(registers.read(reg::CONTINUATION), initial_cont, "CONTINUATION register must not be modified");
    assert_eq!(state.sp, initial_sp, "Stack pointer must not advance");
    assert_eq!(state.control, initial_control, "Control register must not be modified");
}

#[test]
fn test_adversarial_step_after_unbound_symbol_with_uninitialized_trap() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    let code_addr = Address(0o4000);
    let target_addr = Address(0o5000);

    // CallIndirect to a symbol
    bus.write_word(code_addr, Word::new(CdrCode::Jump, DataType::CallIndirect, target_addr.0));
    // Symbol with unbound function cell (Null)
    bus.write_word(target_addr, Word::new(CdrCode::Next, DataType::Symbol, 0x0002_0000));
    bus.write_word(Address(0x0002_0000), Word::new(CdrCode::Next, DataType::HeaderI, 0x10));
    bus.write_word(Address(0x0002_0001), Word::new(CdrCode::Next, DataType::String, 0x0002_1000));
    bus.write_word(Address(0x0002_0002), Word::new(CdrCode::Next, DataType::Null, 0x0000_0000));

    cpu.state.pc = Pc::new(code_addr, Phase::Even);
    cpu.state.halted = false;

    // CallIndirect on unbound symbol must fail on Step 1 when trap vector is uninitialized
    let res = cpu.step(&mut bus);
    assert!(res.is_err(), "CallIndirect on unbound symbol must return Err on Step 1");
    assert!(res.unwrap_err().contains("call-indirect-non-callable-target"));
    assert!(cpu.state.halted, "CPU must be marked halted");
    assert_eq!(cpu.state.pc.address, code_addr, "PC must remain at call instruction");
}
