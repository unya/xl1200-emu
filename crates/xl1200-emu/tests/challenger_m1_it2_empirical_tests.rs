use ivory_core::address::Address;
use ivory_core::cpu::{CpuState, Pc, Phase};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::registers::{reg, InternalRegisters};
use xl1200_emu::subprimitives::FrameSubprimitives;

#[test]
fn test_start_call_unbound_symbol_atomicity() {
    let uncallable_cell_types = [
        DataType::Null,
        DataType::Fixnum,
        DataType::HeaderI,
        DataType::Array,
        DataType::String,
        DataType::Symbol,
    ];

    for cell_type in uncallable_cell_types {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut state = CpuState::new();
        let mut registers = InternalRegisters::default();

        let initial_sp = Address(0o1000);
        let initial_fp = Address(0o700);
        let initial_control = 0x0002_0002;
        let initial_continuation = Word::new(CdrCode::Next, DataType::EvenPc, 0x1234_5678);

        state.sp = initial_sp;
        state.fp = initial_fp;
        state.control = initial_control;
        registers.write(reg::CONTINUATION, initial_continuation);
        registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, initial_control));

        let sym_addr = Address(0x0002_0000);
        let ret_pc = Pc::new(Address(0x0001_0000), Phase::Even);

        // Symbol header, print name, function cell
        bus.write_word(sym_addr, Word::new(CdrCode::Next, DataType::HeaderI, 0x10));
        bus.write_word(sym_addr + 1, Word::new(CdrCode::Next, DataType::String, 0x0002_1000));
        bus.write_word(sym_addr + 2, Word::new(CdrCode::Next, cell_type, 0x0000_0000));

        let sym_word = Word::new(CdrCode::Next, DataType::Symbol, sym_addr.as_u32());

        let res = FrameSubprimitives::start_call(
            &mut state,
            &mut registers,
            &mut bus,
            sym_word,
            ret_pc,
            false,
        );

        assert!(
            res.is_err(),
            "start_call on symbol with function cell {:?} must return Err, got {:?}",
            cell_type,
            res
        );
        assert_eq!(
            state.sp, initial_sp,
            "SP must remain unchanged on unbound symbol error (tag={:?})",
            cell_type
        );
        assert_eq!(
            state.fp, initial_fp,
            "FP must remain unchanged on unbound symbol error (tag={:?})",
            cell_type
        );
        assert_eq!(
            registers.read(reg::CONTINUATION),
            Some(initial_continuation),
            "CONTINUATION must remain unchanged on unbound symbol error (tag={:?})",
            cell_type
        );
        assert_eq!(
            state.control & (1 << 22),
            0,
            "cr.call_started must NOT be set on unbound symbol error (tag={:?})",
            cell_type
        );
        assert_eq!(
            state.control, initial_control,
            "Control register must remain completely unchanged on unbound symbol error (tag={:?})",
            cell_type
        );
    }
}

#[test]
fn test_start_call_uninitialized_vectors_and_non_callable_atomicity() {
    let non_callable_types = [
        DataType::Fixnum,
        DataType::Array,
        DataType::String,
        DataType::Null,
        DataType::HeaderI,
        DataType::Locative,
        DataType::GenericFunction, // uninitialized generic dispatch trap vector
        DataType::Instance,        // uninitialized message dispatch trap vector
    ];

    for tag in non_callable_types {
        let mut bus = SystemBus::new(RomImage::empty());
        let mut state = CpuState::new();
        let mut registers = InternalRegisters::default();

        let initial_sp = Address(0o1000);
        let initial_fp = Address(0o700);
        let initial_control = 0x0002_0002;
        let initial_continuation = Word::new(CdrCode::Next, DataType::EvenPc, 0x1234_5678);

        state.sp = initial_sp;
        state.fp = initial_fp;
        state.control = initial_control;
        registers.write(reg::CONTINUATION, initial_continuation);
        registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, initial_control));

        let fn_word = Word::new(CdrCode::Next, tag, 0x0003_0000);
        let ret_pc = Pc::new(Address(0x0001_0000), Phase::Even);

        let res = FrameSubprimitives::start_call(
            &mut state,
            &mut registers,
            &mut bus,
            fn_word,
            ret_pc,
            false,
        );

        assert!(
            res.is_err(),
            "start_call on non-callable tag {:?} must return Err, got {:?}",
            tag,
            res
        );
        assert_eq!(
            state.sp, initial_sp,
            "SP must remain unchanged on non-callable error (tag={:?})",
            tag
        );
        assert_eq!(
            state.fp, initial_fp,
            "FP must remain unchanged on non-callable error (tag={:?})",
            tag
        );
        assert_eq!(
            registers.read(reg::CONTINUATION),
            Some(initial_continuation),
            "CONTINUATION must remain unchanged on non-callable error (tag={:?})",
            tag
        );
        assert_eq!(
            state.control & (1 << 22),
            0,
            "cr.call_started must NOT be set on non-callable error (tag={:?})",
            tag
        );
        assert_eq!(
            state.control, initial_control,
            "Control register must remain completely unchanged on non-callable error (tag={:?})",
            tag
        );
    }
}

#[test]
fn test_reset_vectors_data_types_and_byte_swapping() {
    // 1. Unswapped ROM (word_count != 26214)
    {
        let mut rom_bytes = vec![0u8; 18464 * 5];
        let word_offset = 0o100 * 5;

        // 1a. EvenPc
        rom_bytes[word_offset] = 0x00;
        rom_bytes[word_offset + 1] = 0xf8;
        rom_bytes[word_offset + 2] = (CdrCode::Next.as_bits() << 6) | (DataType::EvenPc.as_bits() & 0x3F);
        rom_bytes[word_offset + 3] = 0x40;
        rom_bytes[word_offset + 4] = 0x00;
        let rom = RomImage::from_bytes(rom_bytes.clone()).unwrap();
        let bus = SystemBus::new(rom);
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);
        assert_eq!(
            cpu.state.pc,
            Pc::new(Address::BOOT_ROM_START + 0x4000, Phase::Even),
            "EvenPc reset vector must resolve to Phase::Even at target address"
        );

        // 1b. OddPc
        rom_bytes[word_offset + 2] = (CdrCode::Next.as_bits() << 6) | (DataType::OddPc.as_bits() & 0x3F);
        let rom = RomImage::from_bytes(rom_bytes.clone()).unwrap();
        let bus = SystemBus::new(rom);
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);
        assert_eq!(
            cpu.state.pc,
            Pc::new(Address::BOOT_ROM_START + 0x4000, Phase::Odd),
            "OddPc reset vector must resolve to Phase::Odd at target address"
        );

        // 1c. CompiledFunction
        rom_bytes[word_offset + 2] = (CdrCode::Next.as_bits() << 6) | (DataType::CompiledFunction.as_bits() & 0x3F);
        let rom = RomImage::from_bytes(rom_bytes.clone()).unwrap();
        let bus = SystemBus::new(rom);
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);
        assert_eq!(
            cpu.state.pc,
            Pc::new(Address::BOOT_ROM_START + 0x4000, Phase::Even),
            "CompiledFunction reset vector must resolve to Phase::Even at target address"
        );
    }

    // 2. Byte-swapped ROM (word_count == 26214, physical EPROM dump)
    {
        let mut eprom_bytes = vec![0u8; 26214 * 5];
        let word_offset = 0o100 * 5;
        // Data payload: 0x00f8622b, which byte-swaps to 0x00f82b62
        eprom_bytes[word_offset] = 0x00;
        eprom_bytes[word_offset + 1] = 0xf8;
        eprom_bytes[word_offset + 3] = 0x62;
        eprom_bytes[word_offset + 4] = 0x2b;

        // 2a. EvenPc with byte swapping
        eprom_bytes[word_offset + 2] = (CdrCode::Next.as_bits() << 6) | (DataType::EvenPc.as_bits() & 0x3F);
        let rom = RomImage::from_bytes(eprom_bytes.clone()).unwrap();
        let bus = SystemBus::new(rom);
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);
        assert_eq!(
            cpu.state.pc,
            Pc::new(Address::BOOT_ROM_START + 0x2b62, Phase::Even),
            "EvenPc on physical EPROM must byte-swap and set Phase::Even"
        );

        // 2b. OddPc with byte swapping
        eprom_bytes[word_offset + 2] = (CdrCode::Next.as_bits() << 6) | (DataType::OddPc.as_bits() & 0x3F);
        let rom = RomImage::from_bytes(eprom_bytes.clone()).unwrap();
        let bus = SystemBus::new(rom);
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);
        assert_eq!(
            cpu.state.pc,
            Pc::new(Address::BOOT_ROM_START + 0x2b62, Phase::Odd),
            "OddPc on physical EPROM must byte-swap and set Phase::Odd"
        );

        // 2c. CompiledFunction with byte swapping
        eprom_bytes[word_offset + 2] = (CdrCode::Next.as_bits() << 6) | (DataType::CompiledFunction.as_bits() & 0x3F);
        let rom = RomImage::from_bytes(eprom_bytes.clone()).unwrap();
        let bus = SystemBus::new(rom);
        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);
        assert_eq!(
            cpu.state.pc,
            Pc::new(Address::BOOT_ROM_START + 0x2b62, Phase::Even),
            "CompiledFunction on physical EPROM must byte-swap and set Phase::Even"
        );
    }

    // 3. Invalid / Non-callable reset vectors fallback to Pc::RESET (0o777400100:even)
    let invalid_tags = [
        DataType::Fixnum,
        DataType::Null,
        DataType::Symbol,
        DataType::Array,
        DataType::String,
        DataType::HeaderI,
    ];

    for invalid_tag in invalid_tags {
        let mut bus = SystemBus::new(RomImage::empty());
        let entry_word = Word::new(CdrCode::Next, invalid_tag, 0x00f81234);
        bus.write_word_ram(Address::RESET_PC, entry_word);

        let mut cpu = IvoryCpu::new();
        cpu.reset_with_bus(&bus);

        assert_eq!(
            cpu.state.pc,
            Pc::RESET,
            "Reset vector with non-callable tag {:?} must fall back to Pc::RESET",
            invalid_tag
        );
    }
}

#[test]
fn test_call_indirect_instruction_step_atomicity() {
    let mut bus = SystemBus::new(RomImage::empty());
    bus.allow_rom_writes = true;
    let mut cpu = IvoryCpu::new();
    cpu.reset_with_bus(&bus);

    let initial_sp = Address(0o1000);
    let initial_fp = Address(0o700);
    let initial_control = 0x0002_0002;
    let initial_cont = Word::new(CdrCode::Next, DataType::EvenPc, 0x1234_5678);

    cpu.state.sp = initial_sp;
    cpu.state.fp = initial_fp;
    cpu.state.control = initial_control;
    cpu.registers.write(reg::CONTINUATION, initial_cont);
    cpu.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, initial_control));

    let code_addr = Address(0o4000);
    let target_addr = Address(0o5000);

    // CallIndirect to an unbound symbol
    bus.write_word(code_addr, Word::new(CdrCode::Jump, DataType::CallIndirect, target_addr.0));
    bus.write_word(target_addr, Word::new(CdrCode::Next, DataType::Symbol, 0x0002_0000));
    bus.write_word(Address(0x0002_0000), Word::new(CdrCode::Next, DataType::HeaderI, 0x10));
    bus.write_word(Address(0x0002_0001), Word::new(CdrCode::Next, DataType::String, 0x0002_1000));
    bus.write_word(Address(0x0002_0002), Word::new(CdrCode::Next, DataType::Null, 0x0000_0000));

    cpu.state.pc = Pc::new(code_addr, Phase::Even);
    cpu.state.halted = false;

    let res = cpu.step(&mut bus);
    assert!(res.is_err(), "CallIndirect to unbound symbol must return Err");
    assert!(cpu.state.halted, "CPU must halt on CallIndirect error");
    assert_eq!(cpu.state.pc.address, code_addr, "PC must remain at call instruction");
    assert_eq!(cpu.state.sp, initial_sp, "SP must remain untouched");
    assert_eq!(cpu.state.fp, initial_fp, "FP must remain untouched");
    assert_eq!(cpu.registers.read(reg::CONTINUATION), Some(initial_cont), "CONTINUATION must remain untouched");
    assert_eq!(cpu.state.control & (1 << 22), 0, "cr.call_started must NOT be set");
}
