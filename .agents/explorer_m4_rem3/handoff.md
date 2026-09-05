# Handoff Report: Milestone 4 Remediation Explorer 3

**Author**: Milestone 4 Remediation Explorer 3 (`explorer_m4_rem3`)  
**Parent**: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)  
**Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m4_rem3/`  
**Date**: 2026-09-06  
**Type**: Hard Handoff (Investigation & Technical Design Complete)

---

## 1. Observation

1. **`Setup1DArray` Facade**:
   - `crates/xl1200-emu/src/cpu.rs:1030-1038`:
     ```rust
     op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
         let arr_ptr = self.read_operand(inst, bus);
         if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String {
             if inst.addressing_mode() == AddressingMode::SP {
                 return Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()));
             }
             self.push_stack(bus, Word::new(CdrCode::Next, arr_ptr.tag(), arr_ptr.data()));
             self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
             self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, arr_ptr.data()));
             self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
         } else {
     ```
   - `crates/xl1200-emu/tests/m4_adversarial_challenger1_tests.rs:400-405`:
     ```rust
     // EMPIRICAL INCOHERENCY:
     // While AddressingMode::SP fails with Err, AddressingMode::FP succeeds (Ok) and pushes 4 fake words!
     assert!(
         res_fp.is_ok(),
         "Empirical finding: SETUP_1D_ARRAY via AddressingMode::FP succeeds on non-array operand instead of returning Err"
     );
     ```
2. **OpenGenera & VLM Array Setup Ground Truth**:
   - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~:220`:
     ```lisp
     (defopcode setup-1d-array       3 (1 4 (lp fp sp pop signed)))
     (defopcode setup-force-1d-array 4 (1 4 (lp fp sp pop signed)))
     ```
   - `linux-vlm/c-emulator/emulator.c:2503-2519`:
     ```c
     if (TypeArrayP(op2->TAG)) {
       ...
       NextInstruction;
     }
     goto Op2ArrayExceptions; // leads to IllegalOperand
     ```
   - `linux-vlm/alpha-emulator/ifunarra.s:786-788, 841`:
     ```assembly
     subq $17, TypeArray, $3; and $3, 62, $3; bne $3, G14867 # ARRAYEXCEPTION
     ```
3. **UART Test Mock String Injection**:
   - `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:412-421`:
     ```rust
     // 2. Transmit diagnostic characters over Channel A Data (0x00880201)
     let banner = b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n";
     for &ch in banner {
         bus.write_word(Address(Z8530_CHA_DAT_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, ch as u32));
     }

     // 3. Verify UART TX buffer collected output verbatim
     let tx_buf = bus.hardware().unwrap().uart.borrow().channel_a.tx_buffer.clone();
     assert_eq!(&tx_buf[..], banner, "UART Channel A TX buffer must hold emitted banner");
     ```
4. **Missing PC Binary Bounds in Boot Tests**:
   - `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:238-260`:
     Stepping loop checks only `!cpu.state.halted` and `cpu.state.sp.as_u32() < 0o001000000`. PC address is never asserted against valid ROM boundaries (`0o0777400000..0o0777463166`).
5. **Unmapped Memory Execution via `DataType::Null`**:
   - `crates/xl1200-emu/src/bus.rs:113-114`:
     ```rust
     // Default: uninitialized memory returns Null
     Word::new(CdrCode::Next, DataType::Null, 0)
     ```
   - `crates/xl1200-emu/src/cpu.rs:371-375`:
     ```rust
     _ => {
         // Push constant / literal to evaluation stack
         self.push_stack(bus, word);
         self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
     }
     ```
   - When reading unmapped address `0o0777465403` at cycle 647, `bus.read_word` returned `Word(Next, Null, 0)`. Tag `Null` (< 0o60) was treated as a literal push constant, incrementing PC and advancing `SP += 1` indefinitely.

---

## 2. Logic Chain

1. **`Setup1DArray`**:
   - From Observation 1, `cpu.rs` differentiated `AddressingMode::SP` from other modes.
   - From Observation 2, `opdef.lisp` defines `setup-1d-array` as taking 1 argument and 4 outputs, with addressing mode specifying only the operand retrieval source.
   - Both C and Alpha VLM implementations verify that `TypeArrayP(op2->TAG)` is true regardless of whether `op2` was retrieved via SP, FP, LP, Pop, or Immediate.
   - Therefore, the mode differentiation in `cpu.rs` is an artificial facade and must be removed; non-array operands must return `Err` across all addressing modes.
2. **UART Test Mock String**:
   - From Observation 3, host Rust test code wrote `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` directly into the UART register.
   - Under `AGENTS.md §6.2`, injecting hardcoded strings to satisfy assertions is strictly prohibited.
   - Therefore, the string injection must be deleted and replaced with genuine peripheral register testing (RR0 reset status, raw test byte sequence transmission, and Channel B status).
3. **PC Bounds Assertions**:
   - From Observation 4, `m4_boot_integration_tests.rs` did not verify `cpu.state.pc.address`.
   - From Observation 5, when execution escaped ROM at cycle 646 (`0o0777465403`), the missing bound allowed the test to run for 49,354 cycles in unmapped RAM.
   - Therefore, asserting that `cpu.state.pc.address` remains within `Address::BOOT_ROM_START .. Address::BOOT_ROM_START + rom.word_count() as u32` (or mapped kernel RAM) in every stepping loop will immediately catch any escape.
4. **Unmapped Memory Execution Policy**:
   - From Observation 5, unmapped memory read returned `Null: 0`, and the CPU treated `Null` as `PushConstant`.
   - In Ivory architecture, unmapped memory access (NXM) is a bus fault / machine check, and `DataType::Null` is unbound data, never an instruction.
   - Therefore, `SystemBus` must provide `fetch_instruction_word(addr) -> Result<Word, String>` that validates that the address is physically mapped to ROM or RAM, and `cpu.step()` must halt the CPU on unmapped fetches and reject `DataType::Null`.

---

## 3. Caveats

1. **Cycle 22 Resolution Dependency**: Explorer 1 (`explorer_m4_rem1`) is investigating the authentic resolution of the Cycle 22 `CallIndirect` jump to word 3 (`0x04f80000`). Once Explorer 1 remediates Cycle 22, the CPU will execute authentic ROM subroutines rather than falling through the ROM ASCII header to cycle 645.
2. **Bus Transparency Coordination**: Explorer 2 (`explorer_m4_rem2`) is addressing unified PMA RAM storage and octal constant underflows. The `fetch_instruction_word` implementation coordinates cleanly with unified PMA lookups.
3. **Kernel Boot RAM Mapping**: If and when authentic FEP boot routines load `IFEP-Kernel` into RAM from SCSI disk, the valid PC range expands to include `KERNEL_RAM_BASE..=KERNEL_RAM_END` (`0o777441340..=0o777601132`). The bounds helper handles both cases.

---

## 4. Conclusion

All four integrity issues have complete, ground-truth-grounded remediation blueprints detailed in `/home/pl/projects/ivory/.agents/explorer_m4_rem3/report.md`:
1. `Setup1DArray` conditional error suppression is eliminated; all addressing modes unconditionally enforce array type safety.
2. Mock FEP banner string injection in `m4_boot_integration_tests.rs` is replaced with authentic Z8530 UART register testing.
3. Strict PC binary bounds assertions (`BOOT_ROM_START .. BOOT_ROM_START + rom.word_count() as u32`) are specified for all boot stepping loops.
4. An unmapped memory execution policy is formulated with two-tier protection (`SystemBus::fetch_instruction_word` bus fault detection and CPU-level `DataType::Null` sequencer error halts).

---

## 5. Verification Method

1. **`Setup1DArray` Uniform Type Safety**:
   ```bash
   nix develop --command cargo test --test m4_adversarial_challenger1_tests test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency
   nix develop --command cargo test --test m1_macro_inst_challenger_tests test_adversarial_setup_1d_array_type_safety
   ```
   Both tests must pass, confirming that `SP`, `FP`, and `LP` modes all return `Err` on non-array operands.
2. **UART Hardware Register Verification (No Mock Strings)**:
   ```bash
   nix develop --command cargo test --test m4_boot_integration_tests test_m4_tier3_uart_z8530_initialization_and_character_emission
   ```
   Verifies Z8530 Channel A & B status and raw byte transmission without mock strings.
3. **Strict PC Binary Range Bounds**:
   ```bash
   nix develop --command cargo test --test m4_boot_integration_tests test_m4_tier1_authentic_rom_50000_cycles_stepping_without_halts
   ```
   Must assert `assert_pc_within_executable_bounds` on every cycle. Any runaway into unmapped memory immediately fails the test.
4. **Unmapped Memory Execution Rejection**:
   Run unit tests verifying that fetching from an unmapped address via `bus.fetch_instruction_word` returns `Err("Bus fault: ...")` and that `cpu.step()` sets `self.state.halted = true`.
5. **Full Workspace Regression**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   All tests compile and pass cleanly without warnings.
