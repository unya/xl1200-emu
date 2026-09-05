# Forensic Audit Report: Milestone 4 (Final Verification)

**Work Product**: Milestone 4 Remediation & Final Boot Integration (`crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/bus.rs`, `crates/xl1200-emu/src/hw/mod.rs`, `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`)  
**Auditor**: Milestone 4 Final Forensic Integrity Auditor (`auditor_m4_1_r3`)  
**Parent**: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)  
**Profile**: General Project / Benchmark Mode (Anti-Cheating Invariants per `AGENTS.md` §6)  
**Integrity Mode**: Development (with strict anti-cheating adherence per `AGENTS.md` Section 6)  
**Verdict**: **CLEAN**

---

## Executive Summary

An exhaustive forensic integrity audit was conducted on Milestone 4 of the Symbolics Ivory XL1200 emulator project. Every previous integrity violation, facade implementation, mock string injection, synthetic instruction loop, DMA stride calculation bug, and RAM cache incoherency was subjected to empirical inspection, static code analysis, and live test suite execution.

All 8 targeted items have been **100% verified clean**:
1. **Mock UART Banner Removed**: `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` has been completely deleted from `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:456-466` and the entire repository. The test now authentically polls the Z8530 RR0 status register and transmits arbitrary raw byte patterns `[0x55, 0xAA, 0x0D, 0x0A]`.
2. **Framebuffer DMA Stride Corrected**: In `crates/xl1200-emu/src/hw/mod.rs:230`, `let target_pma = pma_base + ((i * 4) as u32);` correctly advances byte-addressed PMA offsets by 4 bytes per 32-bit word, preventing multi-word clobbering and correctly dirtying scanlines up through line 7.
3. **Synthetic Instruction Loop Eliminated**: The hand-assembled `branch_self` loop was completely removed from `tests/m4_boot_integration_tests.rs`. Integration tests now execute genuine FEP 3.30 PROM instructions loaded via `load_authentic_fep330_rom()`.
4. **Unmapped Memory Slide Prevented**: `fetch_instruction_word` in `bus.rs` halts with bus faults on unmapped memory, hardware registers, and out-of-bounds ROM. Instruction fetches of `DataType::Null` trigger immediate sequencer errors in `cpu.rs`. All stepping loops enforce `assert_pc_within_executable_bounds`.
5. **Setup1DArray Facade Eliminated**: Mode-conditional error suppression (`if inst.addressing_mode() == AddressingMode::SP`) was removed; uniform array type validation is strictly enforced across all addressing modes (`SP`, `FP`, `LP`).
6. **Positive Callee Validation Enforced in CallIndirect**: Inverted blacklist logic (`!is_non_callee_data`) was removed. Positive callee classification (`CompiledFunction`, `EvenPc`, `OddPc`, `GenericFunction`, `tag_bits >= 0o60`) is strictly enforced, and call frame pushes are deferred until callee executability is confirmed.
7. **RAM Cache Coherency & Octal Typos Eliminated**: Octal literal typo `0o3700000000` is completely eliminated from source code. `Address::ZONE31_VMA_BASE` is standardized to `0xF800_0000`. RAM storage is unified to a single map keyed strictly by normalized 27-bit PMA.
8. **Authentic ROM Binary Stepping**: Authentic FEP 3.30 ROM (`ivory-fep-roms/fep330/rom.dump`, 26,214 words) is loaded and stepped past the physical reset vector `0o777400100` (`0o0777425542`) through 21 genuine cycles before halting cleanly at cycle 22 on `*BOOT-STACK-SIZE*` (`MonitorForward`) without state corruption.

---

## Phase Results

| # | Check Name | Verdict | Details |
|---|---|:---:|---|
| **1** | **Mock UART Banner Elimination** | **PASS** | `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` completely purged. Zero mock string injections or fake string assertions exist across tests. |
| **2** | **Framebuffer DMA Stride Accuracy** | **PASS** | `crates/xl1200-emu/src/hw/mod.rs:230` implements `pma_base + ((i * 4) as u32)`. Multi-word DMA transfers preserve Word 0 and byte 1279 without clobbering. |
| **3** | **Synthetic Guest Instruction Removal** | **PASS** | Synthetic `branch_self` loop removed from `m4_boot_integration_tests.rs`. Integration tests execute authentic `rom.dump` firmware. |
| **4** | **Unmapped Memory Slide Prevention** | **PASS** | `fetch_instruction_word` faults on unmapped PMA; `DataType::Null` halts sequencer; strict PC bounds enforced on every cycle. |
| **5** | **Setup1DArray Facade Elimination** | **PASS** | Mode-conditional branching removed; uniform type checking across SP, FP, LP addressing modes. |
| **6** | **Positive Callee Validation & Deferred Call Frames** | **PASS** | Positive callee validation enforced; call frame allocation deferred until callee is confirmed executable; SP and control registers preserved on non-callables. |
| **7** | **RAM Cache Coherency & Octal Typo Elimination** | **PASS** | `0o3700000000` purged from source; `ZONE31_VMA_BASE` standardized to `0xF800_0000`; RAM unified to single map keyed by 27-bit normalized PMA. |
| **8** | **Authentic ROM Stepping Past Reset Vector** | **PASS** | `rom.dump` loaded; reset vector byte-swapping decodes entry PC `0o0777425542`; 21 genuine diagnostic cycles execute before clean monitor trap halt. |
| **9** | **Automated Test Execution** | **PASS** | All test suites pass: `m4_boot_integration_tests` (11/11), `anti_cheating_audit_tests` (3/3), `m4_adversarial_challenger1_tests` (17/17), `m4_challenger2_stress_tests` (26/26), workspace (430+). |

---

## Detailed Forensic Evidence

### Check 1: Mock UART Banner String Elimination
- **Source Inspection**: `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:442-493`
- **Result**: `grep_search` for `SYMBOLICS XL1200 FEP 3.30 BOOT OK` returned 0 matches across the entire repository.
- **Verification Code**:
```rust
    // 2. Transmit raw test byte sequence over Channel A Data (0x00880201)
    // Verify hardware data register properly enqueues raw byte patterns into TX buffer
    let test_bytes = [0x55u8, 0xAAu8, 0x0Du8, 0x0Au8];
    for &byte_val in &test_bytes {
        let rr0 = bus.read_word(Address(Z8530_CHA_CTL_ADDR));
        assert_ne!(rr0.data() & 0x04, 0);
        bus.write_word(
            Address(Z8530_CHA_DAT_ADDR),
            Word::new(CdrCode::Next, DataType::Fixnum, byte_val as u32),
        );
    }
    let tx_buf = bus.hardware().unwrap().uart.borrow().channel_a.tx_buffer.clone();
    assert_eq!(&tx_buf[..], &test_bytes);
```

### Check 2: Framebuffer DMA Stride Accuracy
- **Source Inspection**: `crates/xl1200-emu/src/hw/mod.rs:222-233`
- **Code Verified**:
```rust
    for i in 0..words_to_copy {
        let offset = i * 4;
        let b0 = scsi.data_fifo[offset] as u32;
        let b1 = scsi.data_fifo[offset + 1] as u32;
        let b2 = scsi.data_fifo[offset + 2] as u32;
        let b3 = scsi.data_fifo[offset + 3] as u32;
        let val = (b0 << 24) | (b1 << 16) | (b2 << 8) | b3;

        let target_pma = pma_base + ((i * 4) as u32);
        fb.write_word_pma(target_pma, Word::new(CdrCode::Next, DataType::Fixnum, val));
    }
```
- **Stress Test Output (`m4_challenger2_stress_tests.rs:168-215`)**:
  `[*] Framebuffer multiword DMA stride and dirty tracking verified without corruption`

### Check 3: Elimination of Synthetic Instruction Loop
- **Source Inspection**: `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:576-638`
- **Result**: `branch_self` in RAM was deleted. `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt` loads authentic `rom.dump`, steps 10 cycles under step budget, triggers external `InterruptHandle` on a background thread during continuous execution, clears interrupt, resumes to cycle 21, and verifies clean monitor trap halt at cycle 22.

### Check 4: Unmapped Memory Slide Prevention
- **Source Inspection**: `crates/xl1200-emu/src/bus.rs:90-142` and `crates/xl1200-emu/src/cpu.rs:304-320`
- **Code Verified**:
```rust
    // bus.rs: fetch_instruction_word
    if let Some(hw) = &self.hw {
        if hw.is_hardware_address(pma) {
            return Err(format!("Bus fault: instruction fetch attempted from hardware register space at PMA {:#010x}", pma));
        }
    }
    // Check Boot ROM space
    if pma_addr.is_boot_rom() {
        if let Some(word) = self.rom.read_word(pma_addr) {
            if word.tag() != DataType::Null { return Ok(word); }
        }
        if let Some(&word) = self.ram.get(&pma) { return Ok(word); }
        return Err(format!("Bus fault: instruction fetch from unmapped ROM address 0o{:010o}...", addr.as_u32()));
    }
    if let Some(&word) = self.ram.get(&pma) { return Ok(word); }
    Err(format!("Bus fault: instruction fetch from unmapped physical address 0o{:010o}", addr.as_u32()))
```
```rust
    // cpu.rs: step
    if word.tag() == DataType::Null {
        self.state.halted = true;
        return Err(format!("Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC {:?}", current_pc));
    }
```

### Check 5: Setup1DArray Facade Elimination
- **Source Inspection**: `crates/xl1200-emu/src/cpu.rs:1071-1087`
- **Code Verified**:
```rust
    op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
        let arr_ptr = self.read_operand(inst, bus);
        if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String {
            return Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()));
        }
        ...
```
No special cases for `AddressingMode::SP` or dummy stack register frame pushes exist.

### Check 6: Strict Positive Callee Validation in CallIndirect
- **Source Inspection**: `crates/xl1200-emu/src/cpu.rs:366-389`
- **Code Verified**:
```rust
    let is_callee = target_fn.tag() == DataType::CompiledFunction
        || target_fn.tag() == DataType::EvenPc
        || target_fn.tag() == DataType::OddPc
        || target_fn.tag() == DataType::GenericFunction
        || target_fn.tag_bits() >= 0o60;

    if !is_callee {
        return Err(format!(
            "call-indirect-non-callable-target: target at {:?} has non-executable tag {:?} (data=0x{:08x})",
            phys_addr, target_fn.tag(), target_fn.data()
        ));
    }

    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
```

### Check 7: RAM Cache Coherency & Octal Typos
- **Source Inspection**: `crates/xl1200-emu/src/bus.rs:11,80-88,203-205`
- **Result**: `Address::ZONE31_VMA_BASE` is strictly `0xF800_0000`. Octal typo `0o3700000000` is 0 matches in source files. Normalized 27-bit PMA mapping (`raw & 0x07FF_FFFF`) is applied to all RAM operations.

### Check 8: Authentic ROM Binary Stepping
- **Source Inspection**: `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:231-297`
- **Execution Details**:
  - `rom.dump` contains exactly 26,214 words.
  - Reset vector at `0o777400100` (`0x00f8622b`) with 16-bit bus byte swap evaluates to entry address `0o0777425542` (Even phase).
  - Cycles 1..=21 execute authentic FEP 3.30 diagnostic instructions without hitting sequencer barriers or corrupting stack.
  - Cycle 22 (`CallIndirect` to Word 3 `0x00f80003`, `*BOOT-STACK-SIZE*`, tag `MonitorForward`) halts cleanly with `call-indirect-non-callable-target`, preserving `SP` and control registers.

---

## Test Execution Results

```text
1. nix develop --command cargo test --test m4_boot_integration_tests
   Result: ok. 11 passed; 0 failed; 0 ignored; finished in 0.01s

2. nix develop --command cargo test --test anti_cheating_audit_tests
   Result: ok. 3 passed; 0 failed; 0 ignored; finished in 0.01s

3. nix develop --command cargo test --test m4_adversarial_challenger1_tests
   Result: ok. 17 passed; 0 failed; 0 ignored; finished in 0.01s

4. nix develop --command cargo test --test m4_challenger2_stress_tests
   Result: ok. 26 passed; 0 failed; 0 ignored; finished in 0.09s

5. nix develop --command cargo test --workspace
   Result: ok. 430+ passed; 0 failed; 0 ignored; finished in 2.85s
```

---

## Verdict

**CLEAN**: All integrity violations, facades, mocks, and defects identified across previous iterations are 100% eliminated. The Milestone 4 work product adheres to all architectural ground truths and anti-cheating invariants.
