# Adversarial Challenge Report: Milestone 4 Final Verification (Iteration 3)

**Author**: Milestone 4 Challenger 1 (`challenger_m4_1_r3`)  
**Role**: empirical challenger, critic, specialist  
**Working Directory**: `/home/pl/projects/ivory/.agents/challenger_m4_1_r3/`  
**Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`  
**Date**: 2026-09-06  
**Verdict**: **CONFIRMED**

---

## Challenge Summary

**Overall Risk Assessment**: **LOW**

The remediated CPU execution pipeline and bus address transparency have been empirically verified and stress-tested under hostile and boundary conditions. All four target areas identified in the mandate operate with complete mathematical and architectural correctness:
1. Non-callable data cells in `CallIndirect` halt immediately without pushing orphan call frames or corrupting `SP`/`CR`.
2. `Setup1DArray` / `SetupForce1DArray` consistently returns `Err` on non-arrays across all addressing modes (`SP`, `FP`, `LP`).
3. `ZONE31_VMA_BASE` (`0xF800_0000`) and 512K RAM boundaries function without false Boot ROM remapping or zone aliasing.
4. DMA writes to physical PMA are immediately visible to Zone 31 VMA reads through unified single-key PMA storage.

Furthermore, all remediation items from `worker_m4_rem2` (elimination of UART mock banner strings, correction of 4-byte framebuffer DMA stride, and removal of synthetic guest instruction loops) have been verified with 100% pass rates and zero warnings.

---

## Adversarial Challenges & Empirical Results

### Challenge 1: Non-Callable Data Target Handling in `CallIndirect`

- **Assumption Challenged**: Does `CallIndirect` allocate a stack frame header (pushing continuation and control register words, updating `SP`, or setting `cr.call-started`) before verifying that the target cell contains executable code?
- **Attack Scenario**:
  - Target word contains non-executable data types (`DataType::Fixnum`, `DataType::List`, `DataType::Null`, `DataType::Bignum`, `DataType::Symbol`, etc.).
  - Target word contains `DataType::MonitorForward` (e.g. Word 3 `*BOOT-STACK-SIZE*` at cycle 22 of authentic FEP 3.30 PROM execution at PC `0o0777401735`).
- **Code Inspection (`crates/xl1200-emu/src/cpu.rs:347-385`)**:
  - Positive callee validation is evaluated *before* `push_call_frame`:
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
  - Forwarding pointer traversal only follows `OneQForward`, `HeaderForward`, and `ElementForward` (bounded to 8 hops). `MonitorForward` (`0o01`) is strictly excluded from forwarding and classified as non-callee.
- **Empirical Stress Test Results**:
  - `test_challenge2_call_indirect_data_cell_stack_pollution_and_control_leak`: Verified that attempting `CallIndirect` targeting a `Fixnum` returns `Err`, `self.state.sp` remains identical to initial SP, `self.state.control` remains identical, bit 22 (`cr.call-started`) remains 0, and `self.state.pc` does not advance.
  - `test_challenge2_call_indirect_unhandled_data_types_execution_hazard`: Iterated across `List`, `Null`, and `Bignum` data tags. Each invocation returned `Err` with zero stack pollution.
  - `test_challenge5_authentic_fep330_stepping_and_register_integrity`: Stepped 21 authentic cycles of `ivory-fep-roms/fep330/rom.dump`. At cycle 22 (`PC=0o0777401735`), `CallIndirect` targets Word 3 (`*BOOT-STACK-SIZE*`, tag `MonitorForward`). Step cleanly returned `Err("call-indirect-non-callable-target: ... non-executable tag MonitorForward ...")` with SP, CR, and PC uncorrupted.
- **Verdict**: **PASS / CONFIRMED**

---

### Challenge 2: Addressing Mode Consistency in `Setup1DArray` / `SetupForce1DArray`

- **Assumption Challenged**: Does `Setup1DArray` / `SetupForce1DArray` diverge in behavior or allow non-array operands when accessed via non-SP addressing modes (`FP` or `LP`)?
- **Attack Scenario**:
  - Provide non-array operands (`DataType::Fixnum`, `DataType::Symbol`) via `AddressingMode::SP` (offset 0), `AddressingMode::FP` (offset 0), and `AddressingMode::LP` (offset 0).
- **Code Inspection (`crates/xl1200-emu/src/cpu.rs:1071-1076`)**:
  - Operand is resolved via `self.read_operand(inst, bus)`:
    ```rust
    op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
        let arr_ptr = self.read_operand(inst, bus);
        if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String {
            return Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()));
        }
        ...
    ```
  - Rejection is unconditional and evaluated before any array descriptor words are pushed to stack.
- **Empirical Stress Test Results**:
  - `test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency`:
    - In SP mode with `Fixnum` operand: pops operand, returns `Err("setup-array-operand-not-array: got Fixnum")`.
    - In FP mode with `Fixnum` operand: reads FP slot, returns `Err`, SP is completely unchanged (`assert_eq!(cpu.state.sp, sp_before_fp)`).
    - In LP mode with `Fixnum` operand: reads LP slot, returns `Err`, SP is completely unchanged (`assert_eq!(cpu.state.sp, sp_before_lp)`).
  - `test_challenge3_setup_force_1d_array_variants`: Verified identical rejection on `Symbol` operands for `op::SETUP_FORCE_1D_ARRAY` under SP and FP modes.
  - `test_challenge3_setup_1d_array_valid_array_descriptors`: Verified that authentic `Array` structures correctly push the 4 array descriptor words (`arr_ptr`, `header_data`, `locative`, `len`).
- **Verdict**: **PASS / CONFIRMED**

---

### Challenge 3: Zone 31 VMA Isolation and RAM 512K Boundary Remapping

- **Assumption Challenged**: Does `resolve_target_address` falsely remap 512K RAM addresses (`0x0008_0000`) or 1MW RAM addresses (`0x0010_0000`) into Boot ROM space, or misclassify Zone 4–30 VMAs due to bitmask or octal literal flaws?
- **Attack Scenario**:
  - Query `resolve_target_address` on:
    - Base of Zone 31: `0xF800_0000`
    - Collinear Zone 31 VMA pointing to PMA `0x00F8_0000`: `0xF8F8_0000`
    - RAM boundary addresses: `0x0008_0000` (512K words), `0x0008_0042`, `0x0009_0000`, `0x0010_0000` (1MW)
    - Zone 4 VMA base: `0x2000_0000`
- **Code Inspection (`crates/xl1200-emu/src/cpu.rs:252-273`)**:
  ```rust
  pub fn resolve_target_address(raw_addr: u32) -> Address {
      if Address(raw_addr).is_boot_rom() {
          Address(raw_addr)
      } else if raw_addr >= Address::ZONE31_VMA_BASE {
          Address(raw_addr & 0x07FF_FFFF)
      } else if (raw_addr & 0x07F8_0000) == 0x00F8_0000
          || (raw_addr & 0x07F8_0000) == 0x04F8_0000
          || (raw_addr & 0xFFFF_0000) == 0x0500_0000
      {
          let offset = raw_addr & 0x7_FFFF;
          Address::BOOT_ROM_START + offset
      } else {
          Address(raw_addr)
      }
  }
  ```
  - Priority ordering: Direct Boot ROM first, Zone 31 VMA second (before virtual prefixes), authentic ROM routine prefixes third, default 1:1 fallback last.
  - The historical octal typo `0o3700000000` (which evaluated to `0x1F00_0000`) is replaced with `Address::ZONE31_VMA_BASE` (`0xF800_0000`).
- **Empirical Stress Test Results**:
  - `test_challenge1_octal_literal_underflow_typo_in_zone31_check`: Verified `0o3700000000` equals `0x1F00_0000` and confirmed that `resolve_target_address(0x2000_0000)` (Zone 4) preserves `0x2000_0000` intact without bit corruption.
  - `test_challenge1_ram_512k_boundary_false_positive_remapping`: Confirmed `0x0008_0000`, `0x0008_0042`, `0x0009_0000`, and `0x0010_0000` map 1:1 without being intercepted by Boot ROM remapping.
  - `test_challenge1_zone31_pma_aliasing_and_shadowing`: Confirmed `0xF800_0000` -> `PMA 0`, `0xF888_0000` -> `PMA 0x0088_0000`, and `0xF8F8_0000` -> `PMA 0x00F8_0000`.
- **Verdict**: **PASS / CONFIRMED**

---

### Challenge 4: Bus Memory Transparency and PMA vs Zone 31 VMA Coherence

- **Assumption Challenged**: Does writing directly to physical PMA (via SCSI DMA, coprocessor host setup, or peripheral registers) desynchronize with Zone 31 VMA reads due to dual-key caching, buffer desync, or stride truncation?
- **Attack Scenario**:
  - Write a word via Zone 31 VMA `0xFA00_0100`, overwrite via PMA `0x0200_0100`, and read back through VMA `0xFA00_0100`.
  - Simulate multi-word SCSI DMA block transfers directly to physical PMA buffers and read back through Zone 31 VMA.
  - Write words to framebuffer PMA via SCSI DMA and verify that 4-byte word stride (`target_pma = pma_base + (i * 4)`) updates distinct non-overlapping scanline pixels without clobbering preceding words.
- **Code Inspection (`crates/xl1200-emu/src/bus.rs:81-88, 145-205` & `crates/xl1200-emu/src/hw/mod.rs:222-232`)**:
  - `normalize_pma(addr)` converts `raw >= Address::ZONE31_VMA_BASE` to `raw & 0x07FF_FFFF`.
  - `self.ram` is a `HashMap<u32, Word>` indexed strictly by the normalized 27-bit PMA. Both `read_word` and `write_word` normalize addresses before accessing `ram`.
  - In `crates/xl1200-emu/src/hw/mod.rs:230`, framebuffer DMA word offset is `pma_base + ((i * 4) as u32)`.
- **Empirical Stress Test Results**:
  - `test_challenge4_ram_transparency_stale_read_on_zone31_after_pma_write`: Value `0x2222_2222` written to PMA `0x0200_0100` is immediately returned by Zone 31 VMA read at `0xFA00_0100`.
  - `test_challenge4_ram_transparency_scsi_dma_to_zone31_read_desync`: Multi-word DMA transfer to PMA buffer is 100% visible when read via `0xFA10_0000`.
  - `test_challenge4_ram_transparency_dual_key_memory_inflation`: 10 writes via VMA plus 10 writes via PMA create exactly 20 entries in `self.ram`. No duplicate keys.
  - `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking`: Verified that multi-word DMA into Framebuffer PMA preserves Word 0 as `0x11223344`, writes byte 1279 as `0xAB`, and marks scanline 7 dirty.
- **Verdict**: **PASS / CONFIRMED**

---

## Workspace Verification Summary

| Suite / Command | Total Tests | Passed | Failed | Status |
|---|:---:|:---:|:---:|:---:|
| `cargo test --test m4_adversarial_challenger1_tests` | 17 | 17 | 0 | **PASS** |
| `cargo test --test m4_challenger2_stress_tests` | 26 | 26 | 0 | **PASS** |
| `cargo test --test m4_boot_integration_tests` | 11 | 11 | 0 | **PASS** |
| `cargo test --test standalone_tier1_tests` | 85 | 85 | 0 | **PASS** |
| `cargo test --test standalone_tier2_boundaries_tests` | 85 | 85 | 0 | **PASS** |
| `cargo test --test standalone_tier3_combinations_tests` | 20 | 20 | 0 | **PASS** |
| `cargo test --test standalone_tier4_scenarios_tests` | 10 | 10 | 0 | **PASS** |
| `cargo test --workspace` | 338+ | 338+ | 0 | **PASS** |
| `cargo clippy --test m4_boot_integration_tests` | N/A | Clean (0 err/warn) | 0 | **PASS** |
| Anti-cheating mock string audit | N/A | 0 occurrences | 0 | **PASS** |

---

## Unchallenged Areas

- Demand-paged virtual memory Page Hash Table (PHT) hash collisions and multi-level page fault dispatch during full Lisp world booting. (Deferred to Milestone 5).
- Microcode-level floating-point trap emulation for hardware coprocessor FPU accelerators. (Out of scope for Milestone 4).
