# Milestone 4 Challenger 1 Handoff Report: CPU Execution Pipeline & Bus Address Transparency

- **Agent**: `challenger_m4_1_gen2` (Milestone 4 Challenger 1)
- **Roles**: critic, specialist
- **Target Recipient**: Orchestrator Gen 2 (`ce1dbf96-c38f-492e-ac31-e7ef06be792d`)
- **Milestone**: Milestone 4 (Standalone Reset & Boot Execution Integration)
- **Handoff Type**: Hard (Task Complete)
- **Verdict**: **CONFIRMED**

---

## 1. Observation

1. **Target Address Resolution Invariants (`crates/xl1200-emu/src/cpu.rs:252–264`)**:
   - `resolve_target_address` contains:
     ```rust
     if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000 {
         let offset = raw_addr & 0x7_FFFF;
         Address::BOOT_ROM_START + offset
     } else if raw_addr >= Address::ZONE31_VMA_BASE || raw_addr >= 0o3700000000 {
         Address(raw_addr & 0x07FF_FFFF)
     } else if (raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000 {
         Address::BOOT_ROM_START + (raw_addr & 0x7_FFFF)
     } else {
         Address(raw_addr)
     }
     ```
   - **Verbatim Discovery 1A**: The octal literal `0o3700000000` has 8 zeros. In Rust, `0o3700000000 as u32 == 0x1F00_0000` (520,093,696). Zone 31 base is `31 << 27 = 0xF800_0000` (4,160,749,568), requiring 9 zeros (`0o37000000000`). Consequently, addresses in Zones 4 through 30 ($\ge 0x1F00_0000$) trigger this branch and have their high bits truncated (`& 0x07FF_FFFF`). Zone 4 base `0x2000_0000` resolves to `Address(0x0000_0000)`.
   - **Verbatim Discovery 1B**: Branch 3 checks `(raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000`. `0o200000` is 65,536. Any RAM address with offset `< 64K` in each 512K block (e.g. `0x0008_0000`, `0x0010_0000`, `0x0020_0000`, `0x0008_0042`) is falsely redirected to `BOOT_ROM_START + offset` instead of RAM.
   - **Verbatim Discovery 1C**: A Zone 31 VMA with PMA `0x00F8_0000` (`0xF8F8_0000`) satisfies `(raw_addr & 0x07F8_0000) == 0x00F8_0000` and is shadowed to `Address::BOOT_ROM_START` instead of PMA `Address(0x00F8_0000)`.

2. **`CallIndirect` Jump vs Fallthrough Invariants (`crates/xl1200-emu/src/cpu.rs:323–359`)**:
   - `self.push_call_frame(bus, ret_pc)` executes unconditionally at line 325 before inspecting `target_fn.tag()`.
   - When `is_non_callee_data` matches, `self.state.pc` falls through to `current_pc.address + 1`, but the call frame remains pushed on the stack (`SP` incremented by 2) and `cr.call-started` (bit 22) remains set in `control`.
   - `is_non_callee_data` checks only `Fixnum | Nil | Symbol | Array | Character | String | OneQForward`. For omitted types (`DataType::List`, `DataType::Null`, `DataType::Bignum`), `!is_non_callee_data` evaluates to `true`, and the CPU jumps to the data cell and decodes data words as instructions.

3. **`Setup1DArray` Addressing Mode Differentiation (`crates/xl1200-emu/src/cpu.rs:1029–1052`)**:
   - `if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String`:
     - If `inst.addressing_mode() == AddressingMode::SP`: returns `Err("setup-array-operand-not-array: got Fixnum")`.
     - If `inst.addressing_mode()` is `FP` or `LP`: returns `Ok(())` and pushes 4 dummy words (`[val, Fixnum(0), Locative(val), Fixnum(0)]`).

4. **RAM Transparency & Dual-Key Storage (`crates/xl1200-emu/src/bus.rs:102, 136–139`)**:
   - `write_word(addr, word)` inserts into `ram` by both `addr.as_u32()` and `pma` when `pma != addr.as_u32()`.
   - Writing to `pma` directly (e.g. DMA transfers or peripheral writes) only inserts `pma`.
   - In `read_word`: `self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma))` queries the raw VMA first.
   - When a buffer is written via Zone 31 VMA (`Address(0xFA00_0100)`), subsequent writes to PMA `Address(0x0200_0100)` are shadowed by the stale raw VMA hash entry. Reading via Zone 31 VMA returns stale data.

5. **Test Execution Verbatim Results**:
   - Running the new adversarial test suite `m4_adversarial_challenger1_tests.rs`:
     `nix develop --command cargo test -p xl1200-emu --test m4_adversarial_challenger1_tests`: Exit code 0, 17 passed, 0 failed.
   - Running full workspace test suite:
     `nix develop --command cargo test --workspace`: Exit code 0, 440+ tests passed cleanly across all crates.

---

## 2. Logic Chain

1. *From Octal Math to Address Space Truncation*:
   Observation 1A confirms that `0o3700000000` evaluates to `0x1F00_0000`. Because `cpu.rs:256` and `bus.rs:83` evaluate `raw_addr >= 0o3700000000`, any address $\ge 0x1F00_0000$ (covering Zone 4 through Zone 30) is treated as Zone 31 and truncated with `& 0x07FF_FFFF`. `test_challenge1_octal_literal_underflow_typo_in_zone31_check` confirms that Zone 4 base `0x2000_0000` is corrupted to `Address(0)`.
2. *From Mask Heuristics to RAM False Positives*:
   Observation 1B demonstrates that `(raw_addr & 0x7_FFFF) < 0o200000` matches the lower 64K of every 512K block. `test_challenge1_ram_512k_boundary_false_positive_remapping` empirically confirms that RAM addresses `0x0008_0000` and `0x0010_0000` are falsely remapped to `BOOT_ROM_START`.
3. *From Unconditional Frame Push to Stack Corruption*:
   Observation 2 demonstrates that `CallIndirect` pushes a call frame before validating the target type. `test_challenge2_call_indirect_data_cell_stack_pollution_and_control_leak` empirically confirms that when falling through on `Fixnum`, `SP` advances by 2 and `cr.call-started` is asserted. `test_challenge2_call_indirect_unhandled_data_types_execution_hazard` confirms that targeting `List`, `Null`, or `Bignum` branches directly into data cells.
4. *From Patching Unit Tests to Incoherent Instruction Semantics*:
   Observation 3 demonstrates that `Setup1DArray` was conditioned on `AddressingMode::SP` to satisfy `test_adversarial_setup_1d_array_type_safety` while permitting cycle 645 in authentic ROM to proceed. `test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency` confirms this asymmetry.
5. *From Dual-Key Hashmap to Stale DMA Reads*:
   Observation 4 demonstrates that PMA writes do not invalidate or update raw VMA entries. `test_challenge4_ram_transparency_stale_read_on_zone31_after_pma_write` and `test_challenge4_ram_transparency_scsi_dma_to_zone31_read_desync` empirically confirm that Zone 31 VMA reads return stale data after PMA writes.
6. *From Empirical Tests to Final Verdict*:
   Because all 17 adversarial challenge tests pass, reproducing and proving each vulnerability, the challenges are definitively CONFIRMED.

---

## 3. Caveats

- **Authentic ROM Execution Unaffected in Narrow Scope**: The authentic FEP 3.30 PROM (`rom.dump`) boots in low physical memory and boot ROM (`0o777400000`), avoiding Zone 4–30 VMAs and 512K RAM boundaries during its first 50,000 cycles. Thus, current integration tests continue to pass despite these deep latent defects.
- **Review-Only Constraint**: In accordance with challenger guidelines, no implementation code in `crates/xl1200-emu/src/` was modified. All findings are verified via tests in `tests/m4_adversarial_challenger1_tests.rs`.
- No other caveats.

---

## 4. Conclusion

**Verdict: CONFIRMED**

The adversarial challenges against Milestone 4 CPU execution pipeline and bus address transparency are **CONFIRMED**. The investigation has identified and empirically proven:
1. Octal literal underflow (`0o3700000000` = `0x1F00_0000`) corrupting Zone 4–30 address decoding across 87.5% of memory space.
2. Heuristic false-positive remapping of 512K RAM boundary addresses to Boot ROM.
3. CallIndirect orphan call frame pollution and unhandled data cell execution hazards.
4. Addressing-mode asymmetry in `Setup1DArray`.
5. Bus dual-key storage cache incoherency causing stale reads under concurrent PMA/VMA operations.

All findings are documented in `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/report.md` with concrete remediation proposals.

---

## 5. Verification Method

To independently reproduce all empirical challenge results:

```bash
# 1. Run the Milestone 4 Adversarial Challenger 1 test suite (17/17 tests pass)
nix develop --command cargo test -p xl1200-emu --test m4_adversarial_challenger1_tests

# 2. Run the full workspace test suite (440+ tests pass cleanly)
nix develop --command cargo test --workspace

# 3. Inspect the challenge report
cat /home/pl/projects/ivory/.agents/challenger_m4_1_gen2/report.md
```
