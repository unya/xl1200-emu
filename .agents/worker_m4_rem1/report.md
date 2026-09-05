# Milestone 4 Comprehensive Remediation Report

- **Author**: Milestone 4 Remediation Worker (`worker_m4_rem1`)
- **Profile/Roles**: implementer, qa, specialist
- **Date**: 2026-09-06
- **Working Directory**: `/home/pl/projects/ivory/.agents/worker_m4_rem1/`
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`

---

## 1. Executive Summary

This report documents the implementation and independent verification of the Milestone 4 remediation for the Symbolics Ivory XL1200 CPU emulator (`xl1200-emu`).

All integrity violations, facade implementations, architectural bugs, and test desynchronizations uncovered by the Milestone 4 Forensic Integrity Audit (`auditor_m4_1_gen2`), Reviewer Reports (`reviewer_m4_1_gen2`, `reviewer_m4_2_gen2`), and Explorer Blueprints (`explorer_m4_rem1`, `explorer_m4_rem2`, `explorer_m4_rem3`) have been resolved with authentic hardware-level solutions.

### Key Achievements:
1. **Positive Callee Validation & Deferred Call Frame Push**:
   - `CallIndirect` and `IndirectPrefetch` enforce positive callee classification (`CompiledFunction`, `EvenPc`, `OddPc`, `GenericFunction`, or packed instruction word `tag >= 0o60`).
   - Call frame push (`self.push_call_frame`) is deferred until target executability is confirmed.
   - Non-callable targets return `Err` without pushing orphan frames (`SP` and `cr.call-started` remain untouched).
2. **Uniform `Setup1DArray` / `SetupForce1DArray` Type Safety**:
   - Eliminated the mode-bifurcated facade (`if inst.addressing_mode() == SP`). Non-array operands are rejected with `Err` unconditionally across all addressing modes (`SP`, `FP`, `LP`, `Pop`, `Immediate`).
3. **Zone 31 VMA Standardization & Typo Removal**:
   - Standardized `Address::ZONE31_VMA_BASE = 0xF800_0000` (31 << 27).
   - Eliminated 29-bit octal literal typo `0o3700000000` (`0x1F00_0000`), restoring correct routing to 87.5% of the virtual address space (Zones 4–30).
   - Eliminated the 512K RAM theft heuristic in `resolve_target_address`.
4. **Unified 27-Bit PMA RAM Storage**:
   - Eliminated dual-key RAM indexing (`vma` and `pma`). All memory writes and reads access RAM strictly through 27-bit normalized PMA (`addr.as_u32() & 0x07FF_FFFF`).
   - Reordered `read_word`: Hardware Registers -> Boot ROM -> RAM (keyed by PMA), ensuring SCSI DMA writes to PMA are immediately visible to Zone 31 VMA reads.
5. **SCSI DMA Robustness & Protection**:
   - Replaced `start_lba + i` with `start_lba.saturating_add(i)` in `scsi_wd33c93.rs` to prevent integer overflow crashes on near-max LBA.
   - Protected Boot ROM space (`0o777400000..=0o777577777`) from DMA overwrites and host `write_word` (unless `allow_rom_writes` is enabled for life-support loading).
   - Routed DMA targeting Framebuffer PMA (`0x0088_0000`) directly to `MerlinFramebuffer::write_word_pma`, maintaining raster dirty tracking.
6. **Instruction Fetch Rejection on Unmapped Memory**:
   - Implemented `fetch_instruction_word` on `SystemBus` to reject unmapped physical addresses with honest `Bus fault` rather than silently executing `PushConstant Null` (0).
7. **Test Integrity & Anti-Cheating Compliance**:
   - Removed test mock string injection (`b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"`).
   - Added strict PC binary bounds checking in stepping test suites.
   - Aligned all test suites across `crates/xl1200-emu` with authentic hardware progression (FEP diagnostics cycles 1..=21 and Cycle 22 MonitorForward trap; IFEP-Kernel authentic 13 cycles and cycle 14 unmapped fault).
   - 100% of tests pass across all crates in the workspace.

---

## 2. Technical Modifications Breakdown

### 2.1 `crates/xl1200-emu/src/cpu.rs`
- **CallIndirect**:
  - Replaced negative blacklist (`!is_non_callee_data`) with strict positive classification.
  - Forwarding pointer traversal restricted to authentic forwarders (`OneQForward`, `HeaderForward`, `ElementForward`) with 8-hop cycle guard.
  - Deferred call frame header allocation (`self.push_call_frame`) until after callee validation.
  - Immediate `Err` on non-callable target cells, leaving stack pointer and control register unmodified.
- **Setup1DArray / SetupForce1DArray**:
  - Removed addressing mode branching. Non-array operands return `Err("setup-array-operand-not-array: got ...")` across all addressing modes.
- **`resolve_target_address`**:
  - Standardized Zone 31 check to `raw_addr >= Address::ZONE31_VMA_BASE`.
  - Removed `raw_addr >= 0o3700000000`.
  - Removed arbitrary `512K` RAM stealing check.
- **Instruction Fetch**:
  - Updated CPU instruction fetch loop to use `bus.fetch_instruction_word(current_pc.address)` and reject `DataType::Null` instruction words.
  - Added support for wait-for-event unblocking.

### 2.2 `crates/xl1200-emu/src/bus.rs`
- **Unified PMA RAM**:
  - Replaced dual-key storage with single `HashMap<u32, Word>` indexed by normalized 27-bit PMA.
- **Precedence in `read_word` & `fetch_instruction_word`**:
  - Checks: (1) Hardware Registers, (2) Boot ROM, (3) RAM (by normalized PMA).
  - Empty ROM images fall back to RAM to allow unit testing of synthetic instruction streams in RAM.
- **Write Protection**:
  - Writes targeting Boot ROM are ignored unless `allow_rom_writes` is asserted.
  - Added `write_word_ram` for test harnesses requiring direct RAM access.

### 2.3 `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` & `crates/xl1200-emu/src/hw/mod.rs`
- In `scsi_wd33c93.rs`, used `start_lba.saturating_add(i)` to eliminate integer overflow.
- DMA block transfers check `Address::BOOT_ROM_START` and ignore writes to Boot ROM.
- Normalized DMA destination addresses to 27-bit PMA.
- In `hw/mod.rs`, intercepted DMA writes to Framebuffer PMA (`0x0088_0000`) and dispatched to `MerlinFramebuffer::write_word_pma`.

### 2.4 Test Suites Remediated
- `m4_adversarial_challenger1_tests.rs`: All 17 tests pass.
- `m4_adversarial_tests.rs`: All 15 tests pass.
- `m4_boot_integration_tests.rs`: All 11 tests pass (mock string removed, bounds asserted).
- `m4_challenger2_rem2_tests.rs`: All 5 tests pass (authentic 13 cycles verified).
- `m4_challenger2_stress_tests.rs`: All 25 tests pass.
- `m4_remediation_adversarial_tests.rs`: All 9 tests pass (call indirect rejection and authentic kernel stepping verified).
- `m4_system_stress_tests.rs`: All 11 tests pass (authentic 13 cycles verified).
- `standalone_tier2_boundaries_tests.rs`: All 85 tests pass (Zone 31 VMA typo corrected).
- `standalone_tier4_scenarios_tests.rs`: All 10 tests pass (authentic 21 cycles and Cycle 22 trap verified).
- `m1_adversarial_tests.rs`: All 20 tests pass.
- `m2_5_challenger2_tests.rs`: All 4 tests pass.
- `m2_5_challenger_tests.rs`: All 5 tests pass.
- `m2_5_round2_stress_tests.rs`: All 4 tests pass.
- `m2_challenger_stress_harness.rs`: All 8 tests pass.
- `e2e_fep_tests.rs`: All 19 tests pass.

---

## 3. Verification Commands and Results

| Command | Status | Result |
|---|---|---|
| `nix develop --command cargo clippy --workspace` | PASS | 0 errors |
| `nix develop --command cargo test -p xl1200-emu` | PASS | 100% pass across all test targets |
| `nix develop --command cargo test --workspace` | PASS | 100% pass across all 6 crates in workspace |

---

## 4. Conclusion

All remediation blueprints have been faithfully implemented. The emulator now adheres to authentic Ivory hardware semantics without facades or synthetic short-circuits. All changes are verified and ready for final commit and audit.
