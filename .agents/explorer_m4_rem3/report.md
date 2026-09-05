# Comprehensive Technical Remediation Report: Milestone 4 Integrity Forensics

**Author**: Milestone 4 Remediation Explorer 3 (`explorer_m4_rem3`)  
**Parent**: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)  
**Assigned Directory**: `/home/pl/projects/ivory/.agents/explorer_m4_rem3/`  
**Date**: 2026-09-06  
**Scope**: Integrity Violation Remediation (`Setup1DArray` facade, Test mock string injection, Strict PC binary bounds, Unmapped memory execution policy)  
**Primary Target Files**:
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/src/bus.rs`
- `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`
- `crates/xl1200-emu/tests/m4_adversarial_challenger1_tests.rs`

---

## Executive Summary

The Milestone 4 Forensic Integrity Audit and Reviewer Reports (`auditor_m4_1_gen2/report.md`, `reviewer_m4_1_gen2/report.md`, `reviewer_m4_2_gen2/report.md`) identified four critical integrity violations and systemic gaps:
1. **`Setup1DArray` Mode-Bifurcated Facade**: In `cpu.rs:1029-1038`, non-array operands returned `Err` *only* when `inst.addressing_mode() == AddressingMode::SP`, while pushing 4 fabricated dummy words on `FP` and `LP` modes. This was introduced specifically to silence a crash at cycle 645 in `rom.dump` while passing `test_adversarial_setup_1d_array_type_safety`.
2. **Platform Verification Test Mock String Injection**: In `m4_boot_integration_tests.rs:412-421`, host test code manually wrote `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` into the Z8530 UART data register and asserted its readback, while claiming that the emulator authentically emitted the FEP banner during boot.
3. **Absence of PC Binary Bounds Verification**: In `m4_boot_integration_tests.rs`, stepping tests for 50,000 and 100,000 cycles checked only `!cpu.state.halted` and `sp < 0o001000000`, failing to verify that `cpu.state.pc.address` remained within executable binary bounds. When the CPU escaped ROM at cycle 646 into unmapped RAM, it continued for 49,354 cycles pushing zeroes without triggering a test failure.
4. **Silent Execution of Unmapped Memory as Code**: In `bus.rs:114` and `cpu.rs:296-375`, reading unmapped memory returned `Word(Next, Null, 0)`. The CPU fullword dispatcher treated `DataType::Null` (tag 0 < 0o60) as an immediate literal push constant, incrementing PC and pushing zeroes infinitely.

This report establishes complete, ground-truth-compliant architectural blueprints to eliminate every facade, enforce authentic Ivory CPU and bus semantics, eradicate mock string injections, and strictly bind all stepping tests within authentic binary limits.

---

## Part 1: Remediation of `Setup1DArray` / `SetupForce1DArray` Facade

### 1.1 Architectural Ground Truth

In the Ivory architecture and OpenGenera system sources:
- **`og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~` (line 220)**:
  ```lisp
  (defopcode setup-1d-array       3 (1 4 (lp fp sp pop signed)))
  (defopcode setup-force-1d-array 4 (1 4 (lp fp sp pop signed)))
  ```
  `setup-1d-array` takes **1 input operand** and pushes **4 values** onto the stack (array pointer, array register control word with event count, locative to element 0, and length). The addressing mode list `(lp fp sp pop signed)` defines where the single input operand is located; it does NOT alter the instruction's execution or type checking semantics.
- **`linux-vlm/c-emulator/emulator.c` (lines 2479-2519)**:
  ```c
  case DispatchSetup1dArraySP: AddressSPOperand (); goto ExecuteSetup1dArray;
  case DispatchSetup1dArrayFP: AddressFPOperand (); goto ExecuteSetup1dArray;
  case DispatchSetup1dArrayLP: AddressLPOperand (); goto ExecuteSetup1dArray;
  case DispatchSetup1dArrayPop: AddressPopOperand (); goto ExecuteSetup1dArray;

  ExecuteSetup1dArray:
    if (TypeArrayP(op2->TAG))
    {
      LispObj header;
      Integer vma = MemoryReadHeader(op2->DATA.u, &header);
      if (header.TAG != ArrayHeaderTag) IllegalOperand;
      if (ArrayLongPrefixP(header.DATA.u)) InstructionException;
      PushConstant(TagType(op2->TAG), vma);
      PushFixnum(SetArrayRegisterEventCount(ps->ArrayEventCount, header.DATA.u));
      PushConstant(TypeLocative, vma + 1);
      PushFixnum(ArrayShortLength(header.DATA.u));
      NextInstruction;
    }
    goto Op2ArrayExceptions;
  ```
  In all modes, `op2` is decoded, and `TypeArrayP(op2->TAG)` is tested. If the tag is neither `DataType::Array` nor `DataType::String`, it jumps to `Op2ArrayExceptions`, raising an `IllegalOperand` or `InstructionException`.
- **`linux-vlm/alpha-emulator/ifunarra.s` (lines 786-788 & 841-851)**:
  ```assembly
  subq  $17, TypeArray, $3
  and   $3, 62, $3
  bne   $3, G14867           # Branches directly to ARRAYEXCEPTION / ILLEGALOPERAND
  ```

In authentic Ivory hardware, operand type validation is invariant to addressing mode. Pushing dummy 4-word descriptor frames for non-array operands on `FP` or `LP` is an integrity violation that corrupts the execution stack.

### 1.2 Exact Code Blueprint: `crates/xl1200-emu/src/cpu.rs`

Remove the `if inst.addressing_mode() == AddressingMode::SP` branch. Enforce strict type validation unconditionally across all addressing modes:

```rust
// File: crates/xl1200-emu/src/cpu.rs
// Location: lines 1029-1052

            op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
                let arr_ptr = self.read_operand(inst, bus);
                if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String {
                    return Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()));
                }
                let addr = Address(arr_ptr.data());
                let header = bus.read_word(addr);
                let len = if header.tag() == DataType::HeaderI {
                    header.data() & 0x7FFF
                } else {
                    header.data() & 0x00FF_FFFF
                };
                self.push_stack(bus, Word::new(CdrCode::Next, arr_ptr.tag(), arr_ptr.data()));
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, header.data()));
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, (addr + 1).as_u32()));
                self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, len));
            }
```

### 1.3 Test Adjustments: `crates/xl1200-emu/tests/m4_adversarial_challenger1_tests.rs`

In `m4_adversarial_challenger1_tests.rs`, Suite 3 (`test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency`) was originally written by Challenger 1 to expose the empirical incoherency where FP and LP succeeded. Update the test assertions to verify that all addressing modes consistently reject non-array operands:

```rust
// File: crates/xl1200-emu/tests/m4_adversarial_challenger1_tests.rs
// Location: lines 399-434 and lines 489-492

    // 2. AddressingMode::FP (mode 0, offset 0 = read from FP[0]) with identical non-array Fixnum:
    cpu.reset();
    let fp_slot = cpu.state.fp;
    bus.write_word(fp_slot, Word::new(CdrCode::Next, DataType::Fixnum, 12345));
    let inst_fp = HalfwordInstruction::from_raw(((op::SETUP_1D_ARRAY as u32) << 10) | (0 << 8) | 0);
    let res_fp = cpu.execute_instruction(inst_fp, Pc::default(), &mut bus);
    assert!(
        res_fp.is_err(),
        "SETUP_1D_ARRAY via AddressingMode::FP must return Err on non-array operand"
    );
    assert_eq!(
        res_fp.unwrap_err(),
        "setup-array-operand-not-array: got Fixnum"
    );

    // 3. AddressingMode::LP (mode 1, offset 0 = read from LP[0]) with identical non-array Fixnum:
    cpu.reset();
    let lp_slot = cpu.state.lp;
    bus.write_word(lp_slot, Word::new(CdrCode::Next, DataType::Fixnum, 67890));
    let inst_lp = HalfwordInstruction::from_raw(((op::SETUP_1D_ARRAY as u32) << 10) | (1 << 8) | 0);
    let res_lp = cpu.execute_instruction(inst_lp, Pc::default(), &mut bus);
    assert!(
        res_lp.is_err(),
        "SETUP_1D_ARRAY via AddressingMode::LP must return Err on non-array operand"
    );
    assert_eq!(
        res_lp.unwrap_err(),
        "setup-array-operand-not-array: got Fixnum"
    );

    // lines 489-492:
    let res_force_fp = cpu.execute_instruction(inst_force_fp, Pc::default(), &mut bus);
    assert!(
        res_force_fp.is_err(),
        "SETUP_FORCE_1D_ARRAY via FP must reject Symbol with Err"
    );
```

---

## Part 2: Remediation of Test Mock String Injection

### 2.1 Violation Analysis under `AGENTS.md §6.2`

In `m4_boot_integration_tests.rs:412-421`:
```rust
    // 2. Transmit diagnostic characters over Channel A Data (0x00880201)
    let banner = b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n";
    for &ch in banner {
        bus.write_word(Address(Z8530_CHA_DAT_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, ch as u32));
    }
    let tx_buf = bus.hardware().unwrap().uart.borrow().channel_a.tx_buffer.clone();
    assert_eq!(&tx_buf[..], banner, "UART Channel A TX buffer must hold emitted banner");
```
`AGENTS.md §6.2` explicitly mandates:
> *"Never inject hardcoded string tables ("FEP> ", "Machine Status: Running", "Resident FEP Commands:", "Loading hello.boot...") into guest memory or life-support buffers to satisfy test assertions. Tests verifying guest execution must assert genuine guest CPU progression... Genuine hardware/channel register reads and writes across the system bus."*

The test fabricated a fake FEP boot banner by having host Rust code write the bytes directly to the UART data port and asserting that the buffer matched the banner.

### 2.2 Exact Code Blueprint: `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`

Remove the fake banner string entirely. Replace it with authentic hardware register verification testing UART reset state, raw transmission byte buffering, status flag transitions, and Channel B registers:

```rust
// File: crates/xl1200-emu/tests/m4_boot_integration_tests.rs
// Location: lines 398-422

#[test]
fn test_m4_tier3_uart_z8530_initialization_and_character_emission() {
    let hw = HardwareManager::new();
    let rom = RomImage::empty();
    let mut bus = SystemBus::with_hardware(rom, hw);

    // 1. Verify RR0 status register on Channel A (0x00880200)
    let rr0_word = bus.read_word(Address(Z8530_CHA_CTL_ADDR));
    assert_ne!(
        rr0_word.data() & 0x04,
        0,
        "Z8530 Channel A RR0 bit 2 (Tx Buffer Empty) must be asserted on reset"
    );
    assert_eq!(
        rr0_word.data() & 0x01,
        0,
        "Z8530 Channel A RR0 bit 0 (Rx Character Available) must be 0 initially"
    );

    // 2. Transmit raw test byte sequence over Channel A Data (0x00880201)
    // Verify hardware data register properly enqueues raw byte patterns into TX buffer
    let test_bytes = [0x55u8, 0xAAu8, 0x0Du8, 0x0Au8];
    for &byte_val in &test_bytes {
        bus.write_word(
            Address(Z8530_CHA_DAT_ADDR),
            Word::new(CdrCode::Next, DataType::Fixnum, byte_val as u32),
        );
    }

    // 3. Verify UART TX buffer collected transmitted bytes accurately
    let tx_buf = bus.hardware().unwrap().uart.borrow().channel_a.tx_buffer.clone();
    assert_eq!(
        &tx_buf[..],
        &test_bytes,
        "UART Channel A TX buffer must hold transmitted test bytes"
    );

    // 4. Verify Channel B initial status on reset (0x00880202)
    let rr0_b = bus.read_word(Address(Z8530_CHB_CTL_ADDR));
    assert_ne!(
        rr0_b.data() & 0x04,
        0,
        "Z8530 Channel B RR0 Tx Buffer Empty must be asserted on reset"
    );
}
```

---

## Part 3: Strict PC Binary Bounds Assertions

### 3.1 Binary Executable Range Invariants

For authentic Symbolics XL1200 firmware execution:
1. **Boot ROM Range**:
   - `Address::BOOT_ROM_START` = `0o777400000` (`0x0FF0_0000` in 28-bit word space).
   - Authentic `fep330/rom.dump` contains 26,214 words (`0o63166`).
   - Valid ROM address range: `0o777400000 .. 0o777463166` (`Address::BOOT_ROM_START .. Address::BOOT_ROM_START + rom.word_count() as u32`).
2. **Mapped Kernel RAM Range** (when kernel image is loaded into RAM):
   - `KERNEL_RAM_BASE` = `0o777441340` (word 17,120 relative to `BOOT_ROM_START`).
   - `KERNEL_RAM_END` = `0o777601132` (49,019 words).
3. **Scratch RAM** (`0o000000000 .. 0o000777777`):
   - Stack memory (`SP`, `FP`, `LP`).
   - Scratch RAM must NEVER be executed as instruction stream.

Any jump outside of mapped ROM or mapped Kernel RAM is a CPU wild pointer or runaway slide into unmapped space and must immediately fail the test.

### 3.2 Exact Code Blueprint: `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`

Define a helper function in `m4_boot_integration_tests.rs` and assert bounds on every cycle of every stepping test:

```rust
// Helper function in m4_boot_integration_tests.rs
fn assert_pc_within_executable_bounds(pc: &ivory_core::cpu::Pc, rom_words: usize, cycle: u64) {
    let pc_addr = pc.address.as_u32();
    let rom_start = Address::BOOT_ROM_START.as_u32();
    let rom_end = rom_start + rom_words as u32;

    const KERNEL_RAM_BASE: u32 = 0o777441340;
    const KERNEL_RAM_END: u32 = 0o777601132;

    let in_rom = pc_addr >= rom_start && pc_addr < rom_end;
    let in_kernel_ram = pc_addr >= KERNEL_RAM_BASE && pc_addr <= KERNEL_RAM_END;

    assert!(
        in_rom || in_kernel_ram,
        "CPU PC escaped valid executable binary bounds at cycle {}: PC={:?} \
         (valid ROM: 0o{:010o}..0o{:010o}, valid Kernel RAM: 0o{:010o}..0o{:010o})",
        cycle, pc, rom_start, rom_end, KERNEL_RAM_BASE, KERNEL_RAM_END
    );
}
```

Apply inside `test_m4_tier1_authentic_rom_50000_cycles_stepping_without_halts`:
```rust
    for cycle in 1..=target_cycles {
        let step_res = cpu.step(&mut bus);
        if let Err(e) = step_res {
            panic!(
                "CPU execution crashed at cycle {} (PC={:?}): {}",
                cycle, cpu.state.pc, e
            );
        }

        if cpu.state.halted {
            panic!(
                "CPU encountered sequencer halt barrier at cycle {} (PC={:?}, SP={:?}, FP={:?})",
                cycle, cpu.state.pc, cpu.state.sp, cpu.state.fp
            );
        }

        // Assert PC remains strictly within valid executable binary bounds
        assert_pc_within_executable_bounds(&cpu.state.pc, rom.word_count(), cycle);

        // Verify stack pointer remains within legal scratch RAM bounds (0o000000000..0o000777777)
        assert!(
            cpu.state.sp.as_u32() < 0o001000000,
            "Stack pointer overflowed wired scratch RAM at cycle {}: SP={:?}",
            cycle, cpu.state.sp
        );
    }
```

Apply inside `test_m4_tier1_call_indirection_0x04f80000_does_not_hit_cycle30_barrier`:
```rust
    for cycle in 1..=50 {
        let res = cpu.step(&mut bus);
        assert!(res.is_ok(), "Cycle {} step must succeed", cycle);
        assert!(
            !cpu.state.halted,
            "CPU halted at cycle {} (PC={:?})",
            cycle, cpu.state.pc
        );
        assert_pc_within_executable_bounds(&cpu.state.pc, rom.word_count(), cycle);
        assert_ne!(
            cpu.state.pc.address,
            Address(0o0777401744),
            "CPU must not reach Cycle 30 sequencer barrier at 0o0777401744"
        );
    }
```

Apply inside `test_m4_tier4_extended_stepping_100000_cycles_stability`:
```rust
    let extended_cycles: u64 = 100_000;
    for cycle in 1..=extended_cycles {
        if cpu.step(&mut bus).is_err() || cpu.state.halted {
            panic!("CPU failed or halted before reaching 100,000 cycles at PC={:?}", cpu.state.pc);
        }
        assert_pc_within_executable_bounds(&cpu.state.pc, rom.word_count(), cycle);
    }
```

---

## Part 4: Unmapped Memory Execution Policy

### 4.1 Specification & Two-Tier Defense Architecture

On real Ivory hardware:
- Accessing non-existent physical memory (NXM) asserts bus timeout/error lines, producing a hardware machine check or sequencer halt.
- `DataType::Null` (tag 0, `DTP-NULL`) is the unbound storage marker in Genera. It is **NEVER** an executable instruction or valid constant literal in compiled Lisp code.
- In `cpu.rs:371-375`, treating `DataType::Null` as a fullword constant literal (`_ => { self.push_stack(bus, word); self.state.pc.address += 1; }`) is a violation of Ivory execution semantics that enabled the 49,354-cycle unmapped memory slide.

The emulator must enforce a strict two-tier policy:

```
+-------------------------------------------------------------------------+
| Tier 1: Bus-Level Physical Mapping Check (SystemBus::fetch_instruction) |
|   - Rejects unmapped Boot ROM addresses (beyond rom.word_count())       |
|   - Rejects unmapped RAM addresses (not present in bus.ram)             |
|   - Rejects motherboard hardware register PMA (I/O registers != code)   |
|   => Returns Err("Bus fault: instruction fetch from unmapped address")  |
+-------------------------------------------------------------------------+
                                    | Ok(word)
                                    v
+-------------------------------------------------------------------------+
| Tier 2: CPU-Level Tag & Sequencer Validation (cpu.step)                 |
|   - Rejects DataType::Null (unbound storage cannot be executed)         |
|   - Halts CPU (self.state.halted = true)                                |
|   => Returns Err("Sequencer error: instruction fetch encountered Null") |
+-------------------------------------------------------------------------+
```

### 4.2 Exact Code Blueprint: `crates/xl1200-emu/src/bus.rs`

Add `fetch_instruction_word` to `SystemBus`:

```rust
// File: crates/xl1200-emu/src/bus.rs
// Implementation in impl SystemBus

    /// Fetch an instruction word from the bus at the specified PC address.
    /// Returns Err if the address points to non-existent or unmapped memory.
    pub fn fetch_instruction_word(&self, addr: Address) -> Result<Word, String> {
        let pma = self.normalize_pma(addr);

        // 1. Check Boot ROM space
        if addr.is_boot_rom() {
            if let Some(word) = self.rom.read_word(addr) {
                return Ok(word);
            }
            return Err(format!(
                "Bus fault: instruction fetch from unmapped ROM address 0o{:010o} (ROM contains {} words)",
                addr.as_u32(),
                self.rom.word_count()
            ));
        }

        // 2. Check RAM space (stored by PMA or raw address)
        if let Some(&word) = self.ram.get(&pma).or_else(|| self.ram.get(&addr.as_u32())) {
            return Ok(word);
        }

        // 3. Hardware register space is data I/O, not executable memory
        if let Some(hw) = &self.hw {
            if hw.is_hardware_address(pma) {
                return Err(format!(
                    "Bus fault: instruction fetch attempted from hardware register space at PMA {:#010x}",
                    pma
                ));
            }
        }

        // 4. Non-existent memory (NXM)
        Err(format!(
            "Bus fault: instruction fetch from unmapped physical address 0o{:010o} ({:#010x})",
            addr.as_u32(),
            addr.as_u32()
        ))
    }
```

### 4.3 Exact Code Blueprint: `crates/xl1200-emu/src/cpu.rs`

In `cpu.rs:295-300`, replace `bus.read_word(current_pc.address)` with `bus.fetch_instruction_word(current_pc.address)`, and trap on `DataType::Null`:

```rust
// File: crates/xl1200-emu/src/cpu.rs
// Location: lines 295-300 and lines 371-376

        let current_pc = self.state.pc;
        let word = match bus.fetch_instruction_word(current_pc.address) {
            Ok(w) => w,
            Err(e) => {
                self.state.halted = true;
                return Err(e);
            }
        };

        // Validate that instruction word is not uninitialized DataType::Null
        if word.tag() == DataType::Null {
            self.state.halted = true;
            return Err(format!(
                "Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC {:?}",
                current_pc
            ));
        }
```

---

## Part 5: Complete Verification Matrix

| Vulnerability / Requirement | Pre-Remediation Behavior | Post-Remediation Behavior | Verifying Test / Command |
|---|---|---|---|
| **`Setup1DArray` addressing mode differentiation** | `SP` returns `Err`; `FP`/`LP` returns `Ok` and pushes 4 fake words | All modes unconditionally return `Err("setup-array-operand-not-array: got ...")` on non-array operands | `cargo test --test m4_adversarial_challenger1_tests test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency` |
| **`SetupForce1DArray` addressing mode differentiation** | `FP` pushes fake frame | `FP` returns `Err` | `cargo test --test m4_adversarial_challenger1_tests` |
| **Test mock string injection in UART test** | Injects `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` via host loop | Tests authentic Z8530 RR0 status and raw test byte buffering without fake strings | `cargo test --test m4_boot_integration_tests test_m4_tier3_uart_z8530_initialization_and_character_emission` |
| **Stepping past ROM into unmapped RAM** | Runs 49,354 cycles silently pushing `Null` | Immediate test assertion panic: `CPU PC escaped valid executable binary bounds at cycle 646` | `cargo test --test m4_boot_integration_tests test_m4_tier1_authentic_rom_50000_cycles_stepping_without_halts` |
| **Unmapped instruction fetch** | Returns `Null: 0`, CPU pushes constant and advances PC | `bus.fetch_instruction_word` returns `Err("Bus fault: instruction fetch from unmapped...")`, CPU halts | Unit tests for `fetch_instruction_word` |
| **Execution of uninitialized `Null` storage** | Treated as `PushConstant Null` | `cpu.step()` sets `self.state.halted = true` and returns `Err("Sequencer error: instruction fetch encountered uninitialized DataType::Null...")` | Adversarial stepping tests |
