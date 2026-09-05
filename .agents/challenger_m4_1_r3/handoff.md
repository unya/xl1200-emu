# Handoff Report: Milestone 4 Challenger 1 (Iteration 3 Final Verification)

- **Agent**: `challenger_m4_1_r3` (empirical challenger, critic, specialist)
- **Role**: Milestone 4 Final Adversarial Challenger
- **Assigned Directory**: `/home/pl/projects/ivory/.agents/challenger_m4_1_r3/`
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`
- **Target Report**: `/home/pl/projects/ivory/.agents/challenger_m4_1_r3/report.md`
- **Date**: 2026-09-06
- **Type**: Hard Handoff (Task Complete)
- **Verdict**: **CONFIRMED**

---

## 1. Observation

1. **`CallIndirect` / `IndirectPrefetch` Non-Callable Callee Validation (`crates/xl1200-emu/src/cpu.rs:366-385`)**:
   - In `cpu.rs`, callee qualification is validated before call frame construction:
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
   - Target forwarding pointers follow only `OneQForward`, `HeaderForward`, and `ElementForward` (bounded to 8 hops). `MonitorForward` (`0o01`) is strictly excluded from forwarding and classified as a non-callee.
   - When non-callable data cells are called (e.g. Word 3 `*BOOT-STACK-SIZE*`, tag `MonitorForward`), `push_call_frame` is never invoked; `SP`, `FP`, and `control` remain untouched; bit 22 (`cr.call-started`) is not asserted; and `self.state.pc` does not advance into sequencer barriers.

2. **`Setup1DArray` / `SetupForce1DArray` Uniform Array Header Validation (`crates/xl1200-emu/src/cpu.rs:1071-1076`)**:
   - Instruction dispatch validates operand type unconditionally:
     ```rust
     op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
         let arr_ptr = self.read_operand(inst, bus);
         if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String {
             return Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()));
         }
     ```
   - When given non-array operands (`Fixnum`, `Symbol`), `AddressingMode::SP`, `AddressingMode::FP`, and `AddressingMode::LP` all return `Err("setup-array-operand-not-array: got ...")`. Under FP and LP modes, `self.state.sp` is completely unchanged and no descriptor words are pushed.

3. **`resolve_target_address` Zone 31 and 512K RAM Boundaries (`crates/xl1200-emu/src/cpu.rs:252-273`)**:
   - `Address::ZONE31_VMA_BASE` (`0xF800_0000`) is checked before virtual ROM routine prefixes:
     ```rust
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
     ```
   - Addresses in Zone 4 (`0x2000_0000`) are preserved without upper bit masking. Addresses at 512K RAM (`0x0008_0000`), 512K+0x42 (`0x0008_0042`), 512K+64K (`0x0009_0000`), and 1MW (`0x0010_0000`) resolve to `Address(raw_addr)` without false Boot ROM remapping.

4. **Bus Address Transparency & Unified Single-Key PMA Storage (`crates/xl1200-emu/src/bus.rs:81-88, 145-205`)**:
   - `bus.normalize_pma` normalizes all `raw >= Address::ZONE31_VMA_BASE` to `raw & 0x07FF_FFFF`.
   - `bus.ram` (`HashMap<u32, Word>`) is indexed strictly by the normalized 27-bit PMA.
   - SCSI DMA writes to physical PMA are immediately returned by reads via Zone 31 VMA (`0xF800_0000 | PMA`).
   - Framebuffer DMA multi-word stride in `crates/xl1200-emu/src/hw/mod.rs:230` uses `pma_base + ((i * 4) as u32)`, ensuring each 32-bit word occupies distinct 4-byte boundaries without clobbering preceding words.

5. **Empirical Test Results**:
   - `nix develop --command cargo test --test m4_adversarial_challenger1_tests`: 17 passed, 0 failed.
   - `nix develop --command cargo test --test m4_challenger2_stress_tests`: 26 passed, 0 failed.
   - `nix develop --command cargo test --test m4_boot_integration_tests`: 11 passed, 0 failed.
   - `nix develop --command cargo test --workspace`: All 338+ tests pass cleanly.
   - Mock string search: 0 occurrences of `SYMBOLICS XL1200 FEP 3.30 BOOT OK` in repository.
   - Clippy check: `cargo clippy --test m4_boot_integration_tests` exits 0 with 0 warnings for the test file.

---

## 2. Logic Chain

1. **From Observation 1**: Because callee validation is evaluated before `self.push_call_frame(bus, ret_pc)`, calling non-callable data cells (`Fixnum`, `List`, `Null`, `Bignum`, `Symbol`, or `MonitorForward`) immediately returns an error. This prevents stack frame allocation, prevents `SP` corruption, and prevents asserting `cr.call-started` (bit 22).
2. **From Observation 2**: Unconditional operand validation in `Setup1DArray` / `SetupForce1DArray` ensures that non-array inputs are rejected across all addressing modes (`SP`, `FP`, `LP`). Non-SP modes leave `SP` intact and do not synthesize dummy stack frames.
3. **From Observation 3**: Checking `raw_addr >= Address::ZONE31_VMA_BASE` before ROM prefixes prevents Zone 31 addresses like `0xF8F8_0000` from aliasing into Boot ROM space. Eliminating the `0o3700000000` (`0x1F00_0000`) typo prevents Zones 4–30 from being corrupted. Removing the arbitrary 512K condition ensures standard RAM allocations fall through to identity mappings.
4. **From Observation 4**: Standardizing `self.ram` storage on 27-bit normalized PMA guarantees immediate memory coherence between hardware DMA writes to PMA and CPU reads via Zone 31 VMA. Memory inflation from dual keys is completely eliminated, and framebuffer DMA stride correctly writes to 4-byte boundaries.
5. **From Observation 5**: 100% test pass rate across the dedicated adversarial suite, stress suites, boot integration suites, and full workspace confirms that all remediated subsystems operate robustly without regressions.

---

## 3. Caveats

- **Bare-Metal Monitor Forward Handling**: On authentic FEP 3.30 PROM execution at cycle 22 (`0o0777401735`), the emulator halts with an informative error on the non-callable `MonitorForward` tag at Word 3 (`*BOOT-STACK-SIZE*`) rather than invoking a guest monitor trap handler (`%MONITOR-TRAP-VECTOR` = 5112). Wiring guest trap vectors and loading `IFEP-Kernel` from virtual disk is scheduled for Milestone 5.
- No other caveats.

---

## 4. Conclusion

**Verdict: CONFIRMED**

The remediated CPU execution pipeline and bus address transparency are fully verified and sound. All four mandated adversarial challenge areas:
1. `CallIndirect` non-callable target validation (no orphan call frames, untouched `SP`/`CR`),
2. `Setup1DArray` consistent rejection of non-arrays across all addressing modes (`SP`, `FP`, `LP`),
3. `ZONE31_VMA_BASE` (`0xF800_0000`) isolation and 512K RAM boundary transparency, and
4. Immediate coherence between physical PMA DMA writes and Zone 31 VMA reads,
have been empirically validated with zero test failures, zero regressions, and full compliance with the Anti-Cheating & Ground-Truth Principle.

---

## 5. Verification Method

To independently reproduce this verification:

```bash
# 1. Run the dedicated 17-test Milestone 4 Challenger 1 adversarial suite:
nix develop --command cargo test --test m4_adversarial_challenger1_tests

# 2. Run the 26-test Challenger 2 stress suite (verifying framebuffer DMA stride):
nix develop --command cargo test --test m4_challenger2_stress_tests

# 3. Run the M4 boot integration suite:
nix develop --command cargo test --test m4_boot_integration_tests

# 4. Run the full workspace test suite:
nix develop --command cargo test --workspace

# 5. Verify clippy on boot integration tests:
nix develop --command cargo clippy --test m4_boot_integration_tests
```

### Invalidation Conditions
- If calling a data cell via `CallIndirect` alters `SP`, `FP`, or `control`.
- If `Setup1DArray` accepts a non-array operand under `FP` or `LP` mode without returning `Err`.
- If `resolve_target_address(0x0008_0000)` resolves to `BOOT_ROM_START`.
- If `resolve_target_address(0x2000_0000)` has its top bits masked off.
- If writing to PMA `0x0200_0100` does not immediately reflect when reading Zone 31 VMA `0xFA00_0100`.
- If mock string `"SYMBOLICS XL1200 FEP 3.30 BOOT OK"` is found in the repository.
