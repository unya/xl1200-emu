use ivory_core::address::Address;
use ivory_core::instruction::{op, HalfwordInstruction};
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::{PhysicalMemory, SystemBus, PHYSICAL_MEMORY_MASK, PHYSICAL_MEMORY_WORDS};
use xl1200_emu::cpu::IvoryCpu;
use xl1200_emu::subprimitives::alu::{AluSubprimitives, ArithmeticTrap};
use xl1200_emu::subprimitives::bar::{ArrayElementType, ArrayFault, BarRegister, BarSubprimitives};
use xl1200_emu::subprimitives::memory::{MemoryFault, MemorySubprimitives};

// ============================================================================
// 1. 256 MegaWord (2 GiB) Linear Physical Memory Tests
// ============================================================================

#[test]
fn test_physical_memory_8mw_sparse_capacity_and_boundaries() {
    let mut mem = PhysicalMemory::new();
    assert_eq!(mem.capacity_words(), PHYSICAL_MEMORY_WORDS);
    assert_eq!(mem.len(), 0);
    assert!(mem.is_empty());
    assert_eq!(mem.allocated_chunks(), 0);
    // Initial footprint of chunk directory is tiny (32 KiB)
    assert!(mem.allocated_bytes() < 100 * 1024);

    // 1. Write to low memory (PMA 0)
    let low_word = Word::new(CdrCode::Next, DataType::Fixnum, 0x1111_1111);
    mem.write_word(0, low_word);
    assert_eq!(mem.read_word(0), low_word);
    assert_eq!(mem.len(), 1);
    assert_eq!(mem.allocated_chunks(), 1);

    // 2. Write to mid memory (PMA 16MW = 0x0100_0000)
    let mid_pma = 0x0100_0000;
    let mid_word = Word::new(CdrCode::Normal, DataType::Symbol, 0x2222_2222);
    mem.write_word(mid_pma, mid_word);
    assert_eq!(mem.read_word(mid_pma), mid_word);
    assert_eq!(mem.len(), 2);
    assert_eq!(mem.allocated_chunks(), 2);

    // 3. Write to upper boundary of physical bus space (PMA = 256MW - 1 = 0x0FFF_FFFF)
    let top_pma = PHYSICAL_MEMORY_MASK;
    let top_word = Word::new(CdrCode::Jump, DataType::CompiledFunction, 0x3333_3333);
    mem.write_word(top_pma, top_word);
    assert_eq!(mem.read_word(top_pma), top_word);
    assert_eq!(mem.len(), 3);
    assert_eq!(mem.allocated_chunks(), 3);
    // Total heap allocated for 3 chunks is ~1.5 MB, far below 1GB limit!
    assert!(mem.allocated_bytes() < 2 * 1024 * 1024);

    // 4. Test address wrapping modulo 256MW
    let wrapped_pma = 0x1000_0000u32; // 0x1000_0000 wraps to 0
    assert_eq!(mem.read_word(wrapped_pma), low_word);

    // 5. Sparse map export and reload
    let sparse = mem.to_sparse_map();
    assert_eq!(sparse.len(), 3);
    assert_eq!(sparse.get(&0), Some(&low_word));
    assert_eq!(sparse.get(&mid_pma), Some(&mid_word));
    assert_eq!(sparse.get(&top_pma), Some(&top_word));

    // Clear and restore
    mem.clear();
    assert_eq!(mem.len(), 0);
    assert_eq!(mem.allocated_chunks(), 0);
    assert_eq!(mem.read_word(0), Word::NULL);

    mem.load_sparse_map(&sparse);
    assert_eq!(mem.len(), 3);
    assert_eq!(mem.allocated_chunks(), 3);
    assert_eq!(mem.read_word(0), low_word);
    assert_eq!(mem.read_word(mid_pma), mid_word);
    assert_eq!(mem.read_word(top_pma), top_word);
}

// ============================================================================
// 2. ALU and Bitfield Subprimitives Tests
// ============================================================================

#[test]
fn test_subprimitives_alu_bitfields_and_arithmetic() {
    // 1. Common Lisp LDB (size, position, source)
    let src: u32 = 0xABCD_EF12;
    // Extract low 8 bits at pos 0 -> 0x12
    assert_eq!(AluSubprimitives::ldb(8, 0, src), 0x12);
    // Extract 16 bits at pos 8 -> 0xEF
    assert_eq!(AluSubprimitives::ldb(8, 8, src), 0xEF);
    // Extract 4 bits at pos 28 -> 0xA
    assert_eq!(AluSubprimitives::ldb(4, 28, src), 0xA);

    // 2. LDB Rotated (Ivory macroinstruction semantics)
    let rot_res = AluSubprimitives::ldb_rotated(8, 4, 0x0000_00F0);
    assert_eq!(rot_res, 0x00); // 0xF0 << 4 = 0xF00; masked by 8 bits = 0x00

    // 3. Common Lisp DPB (field, size, position, background)
    let bg = 0xFFFF_0000;
    let field = 0xABCD;
    let deposited = AluSubprimitives::dpb(field, 16, 0, bg);
    assert_eq!(deposited, 0xFFFF_ABCD);

    // Deposit 4 bits at position 12
    let dep4 = AluSubprimitives::dpb(0x5, 4, 12, 0x0000_0000);
    assert_eq!(dep4, 0x0000_5000);

    // 4. Fixnum Arithmetic with Overflow
    let w1 = Word::new(CdrCode::Next, DataType::Fixnum, 100);
    let w2 = Word::new(CdrCode::Next, DataType::Fixnum, 250);
    let sum = AluSubprimitives::add_fixnum(w1, w2).expect("Add must succeed");
    assert_eq!(sum.data(), 350);

    let diff = AluSubprimitives::sub_fixnum(sum, w1).expect("Sub must succeed");
    assert_eq!(diff.data(), 250);

    // Overflow check: i32::MAX + 1
    let max_fix = Word::new(CdrCode::Next, DataType::Fixnum, i32::MAX as u32);
    let one_fix = Word::new(CdrCode::Next, DataType::Fixnum, 1);
    assert_eq!(
        AluSubprimitives::add_fixnum(max_fix, one_fix),
        Err(ArithmeticTrap::FixnumOverflow)
    );
}

// ============================================================================
// 3. Memory Subprimitives & Forwarding Pointer Resolution
// ============================================================================

#[test]
fn test_subprimitives_memory_physical_and_forwarding() {
    let mut bus = SystemBus::new(RomImage::empty());

    // 1. Direct PMA access
    let pma = 0x0050_0000;
    let val = Word::new(CdrCode::Next, DataType::Fixnum, 0x42);
    MemorySubprimitives::physical_write(&mut bus, pma, val);
    assert_eq!(MemorySubprimitives::physical_read(&bus, pma), val);

    // 2. Chained forwarding pointers:
    // Cell 1 (0x100) -> OneQForward to Cell 2 (0x200)
    // Cell 2 (0x200) -> HeaderForward to Cell 3 (0x300)
    // Cell 3 (0x300) -> Fixnum 999 (terminal)
    let cell1_addr = Address(0o00000100);
    let cell2_addr = Address(0o00000200);
    let cell3_addr = Address(0o00000300);

    let terminal_word = Word::new(CdrCode::Next, DataType::Fixnum, 999);
    bus.write_word(cell3_addr, terminal_word);
    bus.write_word(
        cell2_addr,
        Word::new(CdrCode::Next, DataType::HeaderForward, cell3_addr.as_u32()),
    );
    bus.write_word(
        cell1_addr,
        Word::new(CdrCode::Next, DataType::OneQForward, cell2_addr.as_u32()),
    );

    let initial = bus.read_word(cell1_addr);
    let (resolved_word, final_addr) = MemorySubprimitives::follow_forwarding(&bus, initial, 10)
        .expect("Chained forwarding resolution must succeed");
    assert_eq!(resolved_word, terminal_word);
    assert_eq!(final_addr, cell3_addr);

    // 3. Forwarding loop detection
    let loop_a = Address(0o00000400);
    let loop_b = Address(0o00000500);
    bus.write_word(
        loop_a,
        Word::new(CdrCode::Next, DataType::OneQForward, loop_b.as_u32()),
    );
    bus.write_word(
        loop_b,
        Word::new(CdrCode::Next, DataType::OneQForward, loop_a.as_u32()),
    );

    let loop_initial = bus.read_word(loop_a);
    let loop_res = MemorySubprimitives::follow_forwarding(&bus, loop_initial, 8);
    assert_eq!(loop_res, Err(MemoryFault::ForwardingDepthExceeded));
}

// ============================================================================
// 4. Base Address Register (BAR) and Array Subprimitives
// ============================================================================

#[test]
fn test_subprimitives_bar_setup_read_and_write() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut bar = BarRegister::default();

    // 1. Setup 1D Array of Fixnums (10 elements)
    let array_addr = Address(0o00001000);
    let header_word = Word::new(CdrCode::Next, DataType::HeaderI, 10);
    bus.write_word(array_addr, header_word);

    // Initialize array elements in RAM: elements at array_addr + 1 + i
    for i in 0..10u32 {
        bus.write_word(
            array_addr + 1 + i,
            Word::new(CdrCode::Next, DataType::Fixnum, (i + 1) * 10),
        );
    }

    BarSubprimitives::setup_array(&mut bar, header_word, array_addr)
        .expect("setup_array must succeed");
    assert_eq!(bar.base, array_addr + 1);
    assert_eq!(bar.length, 10);
    assert!(bar.active);

    // Read elements through BAR
    let elem0 = BarSubprimitives::read_element(&bar, &bus, 0).expect("read elem 0");
    assert_eq!(elem0.data(), 10);
    let elem9 = BarSubprimitives::read_element(&bar, &bus, 9).expect("read elem 9");
    assert_eq!(elem9.data(), 100);

    // Out of bounds check
    let oob = BarSubprimitives::read_element(&bar, &bus, 10);
    assert_eq!(
        oob,
        Err(ArrayFault::BoundsCheckError {
            index: 10,
            length: 10
        })
    );

    // Write element through BAR
    let new_val = Word::new(CdrCode::Next, DataType::Fixnum, 777);
    BarSubprimitives::write_element(&bar, &mut bus, 4, new_val).expect("write elem 4");
    let readback4 = BarSubprimitives::read_element(&bar, &bus, 4).expect("read elem 4");
    assert_eq!(readback4.data(), 777);
    assert_eq!(bus.read_word(array_addr + 1 + 4).data(), 777);

    // 2. Packed 8-bit character array (4 chars per word)
    let str_bar = BarRegister {
        base: Address(0o00002000),
        length: 8,
        element_type: ArrayElementType::Character,
        byte_packing: 8,
        elements_per_word: 4,
        leader_length: 0,
        active: true,
    };

    // Pack "ABCD" into word 0 (little-endian byte order: A=0x41 at byte 0, B=0x42 at byte 1...)
    let word0 = 0x44_43_42_41; // 'D', 'C', 'B', 'A'
    let word1 = 0x48_47_46_45; // 'H', 'G', 'F', 'E'
    bus.write_word(str_bar.base, Word::new(CdrCode::Next, DataType::Fixnum, word0));
    bus.write_word(str_bar.base + 1, Word::new(CdrCode::Next, DataType::Fixnum, word1));

    let ch0 = BarSubprimitives::read_element(&str_bar, &bus, 0).expect("char 0");
    assert_eq!(ch0.tag(), DataType::Character);
    assert_eq!(ch0.data(), 0x41); // 'A'

    let ch1 = BarSubprimitives::read_element(&str_bar, &bus, 1).expect("char 1");
    assert_eq!(ch1.data(), 0x42); // 'B'

    let ch7 = BarSubprimitives::read_element(&str_bar, &bus, 7).expect("char 7");
    assert_eq!(ch7.data(), 0x48); // 'H'

    // Modify char 1 from 'B' to 'Z' (0x5A)
    BarSubprimitives::write_element(
        &str_bar,
        &mut bus,
        1,
        Word::new(CdrCode::Next, DataType::Character, 0x5A),
    )
    .expect("write char 1");
    let ch1_updated = BarSubprimitives::read_element(&str_bar, &bus, 1).expect("read updated");
    assert_eq!(ch1_updated.data(), 0x5A);
    // Verify surrounding bytes 'A', 'C', 'D' were preserved
    assert_eq!(BarSubprimitives::read_element(&str_bar, &bus, 0).unwrap().data(), 0x41);
    assert_eq!(BarSubprimitives::read_element(&str_bar, &bus, 2).unwrap().data(), 0x43);

    // 3. Block read / write slice
    let mut block_dest = [Word::NULL; 4];
    BarSubprimitives::block_read_slice(&mut bar, &bus, 4, &mut block_dest)
        .expect("block read");
    assert_eq!(block_dest[0].data(), 10);
    assert_eq!(block_dest[1].data(), 20);
    // BAR base auto-advanced by 4
    assert_eq!(bar.base, array_addr + 1 + 4);
}

// ============================================================================
// 5. CPU Instruction Pipeline & Fast Array Macroinstructions
// ============================================================================

#[test]
fn test_cpu_pipeline_setup_and_fast_aref_aset() {
    let mut cpu = IvoryCpu::new();
    cpu.reset();
    let mut bus = SystemBus::new(RomImage::empty());

    let array_addr = Address(0o00005000);
    let header_word = Word::new(CdrCode::Next, DataType::HeaderI, 5);
    bus.write_word(array_addr, header_word);
    for i in 0..5u32 {
        bus.write_word(
            array_addr + 1 + i,
            Word::new(CdrCode::Next, DataType::Fixnum, (i + 1) * 100),
        );
    }

    // Push array pointer to stack
    let array_ptr = Word::new(CdrCode::Next, DataType::Array, array_addr.as_u32());
    cpu.push_stack(&mut bus, array_ptr);

    // Execute SETUP_1D_ARRAY (pops array_ptr, pushes 4-word frame, arms bar[0])
    let pc = cpu.state.pc;
    let setup_inst = HalfwordInstruction::from_raw(((op::SETUP_1D_ARRAY as u32) << 10) | (2 << 8) | 0);
    cpu.execute_instruction(setup_inst, pc, &mut bus).expect("SETUP_1D_ARRAY");

    assert!(cpu.bar[0].active, "BAR0 must be active after SETUP_1D_ARRAY");
    assert_eq!(cpu.bar[0].base, array_addr + 1);
    assert_eq!(cpu.bar[0].length, 5);

    // Execute FAST_AREF_1 with index 2 (from immediate literal or stack)
    // Push index 2 onto stack
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    let fast_aref = HalfwordInstruction::from_raw(((op::FAST_AREF_1 as u32) << 10) | (2 << 8) | 0);
    cpu.execute_instruction(fast_aref, pc, &mut bus).expect("FAST_AREF_1");

    let popped = cpu.pop_stack(&mut bus);
    assert_eq!(popped.data(), 300, "FAST_AREF_1 must return element 2 = 300");

    // Execute FAST_ASET_1: value 999 to index 2
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 999));
    cpu.push_stack(&mut bus, Word::new(CdrCode::Next, DataType::Fixnum, 2));
    let fast_aset = HalfwordInstruction::from_raw(((op::FAST_ASET_1 as u32) << 10) | (2 << 8) | 0);
    cpu.execute_instruction(fast_aset, pc, &mut bus).expect("FAST_ASET_1");

    // Verify memory was updated
    assert_eq!(bus.read_word(array_addr + 1 + 2).data(), 999);
}

#[test]
fn test_memory_config_8mw_defaults_and_geometry() {
    use xl1200_emu::bus::MemoryConfig;

    let config = MemoryConfig::default();
    assert_eq!(config, MemoryConfig::Ram8Mw, "Default memory config must be Ram8Mw");

    // 8 MegaWords geometry (XL1200 physical motherboard layout)
    assert_eq!(config.ram_words(), 8 * 1024 * 1024);
    assert_eq!(config.max_ram_pma(), 0x007F_FFFF);
    assert_eq!(config.quanta_count(), 128); // 128 * 64KW = 8MW
    assert_eq!(config.page_count(), 32_768); // 32,768 * 256w = 8MW

    let bus = SystemBus::new(RomImage::empty());
    assert_eq!(bus.memory_config(), MemoryConfig::Ram8Mw);
    assert_eq!(bus.ram_capacity_words(), 8 * 1024 * 1024);
    assert_eq!(bus.ram_quanta_count(), 128);
    assert_eq!(bus.ram_page_count(), 32_768);
    assert_eq!(bus.main_memory_map_entries(), vec![(0, 128)]);

    // Boundary check: 0x007F_FFFF is valid main RAM, 0x0080_0000 is outside
    assert!(bus.is_main_ram(0x007F_FFFF));
    assert!(!bus.is_main_ram(0x0080_0000));
}

#[test]
fn test_memory_config_future_expansion_parameters() {
    use xl1200_emu::bus::MemoryConfig;

    // 64 MegaWords (Power-of-Two expanded)
    let c64 = MemoryConfig::Ram64Mw;
    assert_eq!(c64.ram_words(), 64 * 1024 * 1024);
    assert_eq!(c64.max_ram_pma(), 0x03FF_FFFF);
    assert_eq!(c64.quanta_count(), 1024);
    assert_eq!(c64.page_count(), 262_144);

    // 127 MegaWords (Max contiguous VMA=PMA window)
    let c127 = MemoryConfig::Ram127Mw;
    assert_eq!(c127.ram_words(), 127 * 1024 * 1024);
    assert_eq!(c127.max_ram_pma(), 0x07EF_FFFF);
    assert_eq!(c127.quanta_count(), 2032);
    assert_eq!(c127.page_count(), 520_192);

    // 256 MegaWords (Full 28-bit physical bus capacity)
    let c256 = MemoryConfig::Ram256Mw;
    assert_eq!(c256.ram_words(), 256 * 1024 * 1024);
    assert_eq!(c256.max_ram_pma(), 0x0FFF_FFFF);
    assert_eq!(c256.quanta_count(), 4096);
    assert_eq!(c256.page_count(), 1_048_576);

    let mut bus = SystemBus::new(RomImage::empty());
    bus.set_memory_config(MemoryConfig::Ram64Mw);
    assert_eq!(bus.memory_config(), MemoryConfig::Ram64Mw);
    assert_eq!(bus.ram_capacity_words(), 64 * 1024 * 1024);
    assert_eq!(bus.ram_quanta_count(), 1024);
    assert_eq!(bus.main_memory_map_entries(), vec![(0, 1024)]);
    assert!(bus.is_main_ram(0x03FF_FFFF));
    assert!(!bus.is_main_ram(0x0400_0000));
}

#[test]
fn test_system_bus_8mw_configuration_isolation_and_map() {
    let mut bus = SystemBus::new(RomImage::empty());

    // Write at the very top of 8MW RAM space (0x007F_FFFF)
    let top_8mw_addr = Address(0x007F_FFFF);
    let top_word = Word::new(CdrCode::Next, DataType::Fixnum, 0x8888_8888);
    bus.write_word(top_8mw_addr, top_word);

    assert_eq!(bus.read_word(top_8mw_addr), top_word);
    assert!(bus.is_main_ram(top_8mw_addr.as_u32()));

    // Verify main memory map for Genera storage setup
    let mmm = bus.main_memory_map_entries();
    assert_eq!(mmm.len(), 1);
    assert_eq!(mmm[0], (0, 128), "MMPT-Y quantum=0, n_quanta=128 (8MW)");
}

