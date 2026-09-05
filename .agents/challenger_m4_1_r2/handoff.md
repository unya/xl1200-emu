# Handoff Report: Milestone 4 Challenger 1 (Iteration 2 Verification)

- **Agent**: `challenger_m4_1_r2` (empirical-challenger, critic, specialist)
- **Role**: Milestone 4 Adversarial Challenger
- **Working Directory**: `/home/pl/projects/ivory/.agents/challenger_m4_1_r2/`
- **Target Report**: `/home/pl/projects/ivory/.agents/challenger_m4_1_r2/report.md`
- **Date**: 2026-09-06
- **Verdict**: **CONFIRMED**

---

## 1. Observation

1. **`crates/xl1200-emu/src/cpu.rs:366-384`**:
   - Callee tag validation is strictly performed before frame allocation:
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
     ```
   - `self.push_call_frame(bus, ret_pc)` executes only on lines 388 after `is_callee` is verified `true`.
2. **`crates/xl1200-emu/src/cpu.rs:1071-1075`**:
   - `Setup1DArray` / `SetupForce1DArray` unconditionally checks:
     ```rust
     let arr_ptr = self.read_operand(inst, bus);
     if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String {
         return Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()));
     }
     ```
   - No addressing mode check or dummy stack synthesis exists.
3. **`crates/xl1200-emu/src/cpu.rs:250-272` & `crates/xl1200-emu/src/bus.rs:81-88`**:
   - In `resolve_target_address`:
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
   - In `normalize_pma`:
     ```rust
     pub fn normalize_pma(&self, addr: Address) -> u32 {
         let raw = addr.as_u32();
         if raw >= Address::ZONE31_VMA_BASE {
             raw & 0x07FF_FFFF
         } else {
             raw
         }
     }
     ```
   - Octal literal typo `0o3700000000` (`0x1F00_0000`) and the 512K RAM boundary check `(raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000` have been completely removed.
4. **`crates/xl1200-emu/src/bus.rs:145-205` & `crates/xl1200-emu/src/hw/scsi_wd33c93.rs:367-405`**:
   - `bus.ram` is `HashMap<u32, Word>` indexed strictly by 27-bit normalized PMA.
   - SCSI DMA `transfer_dma_to_memory` normalizes `dest_addr` to `pma_base = dest_addr.as_u32() & 0x07FF_FFFF` when `dest_addr >= Address::ZONE31_VMA_BASE` and inserts words directly into `ram.insert(target_pma, Word::new(...))`.
   - Boot ROM addresses during DMA are protected (`if Address(target_pma).is_boot_rom() { continue; }`).
5. **Empirical Test Run Results**:
   - `nix develop --command cargo test --test m4_adversarial_challenger1_tests`:
     ```
     running 17 tests
     test test_challenge1_octal_literal_underflow_typo_in_zone31_check ... ok
     test test_challenge1_rom_offset_overflow_beyond_64k_boundary ... ok
     test test_challenge1_modifier_bits_0x04f8_vs_0x00f8_and_offsets ... ok
     test test_challenge1_ram_512k_boundary_false_positive_remapping ... ok
     test test_challenge1_zone31_pma_aliasing_and_shadowing ... ok
     test test_challenge2_call_indirect_jump_to_valid_functions ... ok
     test test_challenge2_call_indirect_unhandled_data_types_execution_hazard ... ok
     test test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency ... ok
     test test_challenge2_call_indirect_data_cell_stack_pollution_and_control_leak ... ok
     test test_challenge2_call_indirect_multihop_forwarding_depth_limit ... ok
     test test_challenge4_ram_transparency_dual_key_memory_inflation ... ok
     test test_challenge3_setup_force_1d_array_variants ... ok
     test test_challenge3_setup_1d_array_valid_array_descriptors ... ok
     test test_challenge4_ram_transparency_stale_read_on_zone31_after_pma_write ... ok
     test test_challenge4_ram_transparency_scsi_dma_to_zone31_read_desync ... ok
     test test_challenge5_reset_vector_byte_swap_distinction ... ok
     test test_challenge5_authentic_fep330_stepping_and_register_integrity ... ok

     test result: ok. 17 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.01s
     ```
   - `nix develop --command cargo test --workspace`:
     Exited with code 0 (all unit, doc, and integration tests passed across all crates).
   - `nix develop --command cargo clippy --workspace`:
     Exited with code 0 (0 errors).

---

## 2. Logic Chain

1. **From Observation 1**: Deferring call frame allocation until after positive callee validation guarantees that calling non-callable data cells (such as `Fixnum`, `List`, `Null`, `Bignum`, or `MonitorForward`) halts immediately with an informative `Err`, leaving `SP`, `FP`, and `control` unmodified. Stack pollution and control register leakage are eliminated.
2. **From Observation 2**: Replacing mode-dependent branching in `Setup1DArray` / `SetupForce1DArray` with unconditional array header validation ensures that passing non-array operands consistently returns `Err` across all addressing modes (`SP`, `FP`, `LP`), restoring instruction orthogonality and eliminating dummy stack generation.
3. **From Observation 3**: Removing `0o3700000000` (`0x1F00_0000`) and standardizing on `Address::ZONE31_VMA_BASE` (`0xF800_0000`) prevents addresses in Zones 4–30 from being misclassified as Zone 31. Removing the arbitrary 512K condition prevents RAM addresses such as `0x0008_0000` and `0x0010_0000` from being falsely remapped to `BOOT_ROM_START`.
4. **From Observation 4**: Keying `ram` strictly by 27-bit normalized PMA guarantees that direct PMA writes (such as SCSI DMA block transfers) immediately update the exact same memory entry queried by Zone 31 VMA reads (`0xF800_0000 | PMA`). Dual-key memory inflation and stale VMA reads are completely resolved.
5. **From Observation 5**: All 17 empirical tests in `m4_adversarial_challenger1_tests` and 100% of workspace tests pass cleanly, proving that the remediated CPU pipeline and bus memory model operate with authentic fidelity.

---

## 3. Caveats

- **Monitor Trap Table Dispatch**: The bare emulator returns an `Err` on `MonitorForward` targets (such as Word 3 `*BOOT-STACK-SIZE*` at cycle 22) rather than invoking a guest monitor trap handler (`%MONITOR-TRAP-VECTOR` = 5112). This is authentic bare-metal behavior until full kernel exception vector tables are wired in Milestone 5+.
- No other caveats.

---

## 4. Conclusion

**Verdict: CONFIRMED**

The Milestone 4 remediation performed by `worker_m4_rem1` is confirmed to be genuine, comprehensive, and robust. All five assigned challenge vectors have been verified:
1. `CallIndirect` / `IndirectPrefetch` non-callable data targets do not push orphan call frames or modify `SP`/`CR`.
2. `Setup1DArray` / `SetupForce1DArray` returns `Err` symmetrically across all addressing modes.
3. `ZONE31_VMA_BASE` (`0xF800_0000`) correctly isolates Zone 31 and preserves Zones 4–30.
4. 512K RAM boundaries (`0x0008_0000`, `0x0010_0000`) are not stolen by Boot ROM remapping.
5. DMA writes to PMA are immediately visible to Zone 31 VMA readers without cache desynchronization.

---

## 5. Verification Method

To independently reproduce this verification:

```bash
# 1. Run the dedicated 17-test Milestone 4 Challenger 1 harness:
nix develop --command cargo test --test m4_adversarial_challenger1_tests

# 2. Run the complete workspace test suite:
nix develop --command cargo test --workspace

# 3. Verify workspace clippy compliance:
nix develop --command cargo clippy --workspace
```

### Invalidation Conditions
- If calling a `Fixnum`, `List`, `Null`, or `Bignum` via `CallIndirect` advances `SP` or sets `cr.call-started` (bit 22).
- If `Setup1DArray` or `SetupForce1DArray` accepts a non-array operand under `FP` or `LP` mode without returning `Err`.
- If `resolve_target_address(0x2000_0000)` strips upper bits or maps to address 0.
- If `resolve_target_address(0x0008_0000)` resolves to `BOOT_ROM_START`.
- If writing a word to PMA `0x0200_0100` is not reflected when reading Zone 31 VMA `0xFA00_0100`.
