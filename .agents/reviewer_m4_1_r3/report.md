# Review & Adversarial Critic Report: Milestone 4 Final Review 1 (Iteration 3)

- **Reviewer / Critic**: Milestone 4 Final Reviewer 1 (`reviewer_m4_1_r3`)
- **Roles**: Reviewer, Adversarial Critic
- **Assigned Directory**: `/home/pl/projects/ivory/.agents/reviewer_m4_1_r3/`
- **Target Work Product**: Milestone 4 Remediation commit `vypyusrn` (`e5f40748`)
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`
- **Date**: 2026-09-06
- **Status**: Complete

---

## Review Summary

**Verdict**: **APPROVE**

**Rationale**:
All six required review items and previously identified integrity violations / architectural defects have been verified as completely and genuinely resolved in commit `vypyusrn` (`e5f40748`):
1. **Mock UART Banner Elimination**: `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` was completely expunged from `crates/xl1200-emu/tests/m4_boot_integration_tests.rs` (and the entire workspace) and replaced with authentic Z8530 status checks (asserting RR0 bit 2 Tx Buffer Empty and RR0 bit 0 Rx Character Available) and raw byte transfers (`[0x55, 0xAA, 0x0D, 0x0A]`).
2. **Framebuffer DMA Stride Resolution**: `crates/xl1200-emu/src/hw/mod.rs:230` now correctly advances `target_pma` by 4 bytes per 32-bit word (`let target_pma = pma_base + ((i * 4) as u32);`). Stress testing (`test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking`) verifies non-overlapping 1,280-byte sector DMA without clobbering preceding words and with correct dirty line tracking through scanline 7.
3. **Synthetic Instruction Stream Removal & Honest Scope Alignment**: The hand-assembled `branch_self` loop in `tests/m4_boot_integration_tests.rs:549-568` was removed. `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt` now runs 100% authentic FEP 3.30 PROM code (`load_authentic_fep330_rom()`), testing step budgets, concurrent external interruption via `InterruptHandle`, resumption to cycle 21, and clean halting on unhandled `MonitorForward` at cycle 22. In addition, tests were honestly renamed (`test_m4_tier1_authentic_rom_stepping_to_monitor_trap` and `test_m4_tier4_stepping_stability_to_monitor_trap`).
4. **Positive Callee Validation & Deferred Call Frame**: In `crates/xl1200-emu/src/cpu.rs:369-389`, `CallIndirect` explicitly validates that the target is executable (`CompiledFunction`, `EvenPc`, `OddPc`, `GenericFunction`, or `tag >= 0o60`). Frame allocation (`push_call_frame`) is strictly deferred until callee validity is established. Non-callable targets halt cleanly with `Err` without corrupting `SP`, `FP`, `LP`, or control register `call-started`.
5. **Uniform Array Type Safety**: `Setup1DArray` and `SetupForce1DArray` in `cpu.rs:1071-1076` enforce strict array/string type checking uniformly across all addressing modes (`SP`, `FP`, `LP`), eliminating the previously flagged bypass facade.
6. **Standardized Zone 31 Base & Unified 27-Bit PMA RAM Coherence**: `Address::ZONE31_VMA_BASE` is standardized to `0xF800_0000` (`0o3700000000` eliminated). Physical RAM storage is unified into a single map keyed strictly by normalized 27-bit PMA, guaranteeing full read-after-write coherence between Zone 31 VMA accesses and physical PMA accesses.

All automated test suites compile and pass 100%:
- `cargo build --workspace`: Clean (0 errors, 0 warnings).
- `cargo test --test m4_boot_integration_tests`: 11/11 passed.
- `cargo test --test m4_adversarial_challenger1_tests`: 17/17 passed.
- `cargo test --test m4_challenger2_stress_tests`: 26/26 passed.
- `cargo test --test anti_cheating_audit_tests`: 3/3 passed.
- `cargo test --workspace`: 430+ passed across all crates.

---

## Detailed Findings & Resolutions

### Finding 1 (Previously Critical — Integrity Violation): Retained Mock UART Banner
- **Prior State**: `m4_boot_integration_tests.rs:457` injected `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` via host code to satisfy an assertion checking `tx_buf`.
- **Verified Fix in `vypyusrn`**:
  - Code at lines 448–493 replaced the mock banner with:
    1. Inspection of initial Z8530 status: RR0 bit 2 (`Tx Buffer Empty` = 0x04 asserted) and bit 0 (`Rx Character Available` = 0x00).
    2. Transmission of raw non-string test bytes `[0x55, 0xAA, 0x0D, 0x0A]` while actively polling RR0 bit 2 before each write.
    3. Verification of `tx_buf == &[0x55, 0xAA, 0x0D, 0x0A]`.
    4. Verification of Channel B RR0 status on reset (`0x00880202`).
  - Global codebase grep for `SYMBOLICS XL1200 FEP 3.30 BOOT OK` returned 0 occurrences.
- **Status**: **RESOLVED** (Pass).

### Finding 2 (Previously Critical — Architectural Defect): Framebuffer DMA Stride Under-Indexing
- **Prior State**: In `crates/xl1200-emu/src/hw/mod.rs:230`, `target_pma` advanced by `(i as u32)` (1 byte) instead of 4 bytes per word, causing subsequent words to overwrite 3 bytes of preceding words in `MerlinFramebuffer`.
- **Verified Fix in `vypyusrn`**:
  - `hw/mod.rs:230` now specifies: `let target_pma = pma_base + ((i * 4) as u32);`.
  - Because `MerlinFramebuffer::write_word_pma` computes offset as `(pma - FB_BASE_ADDR) as usize` and writes 4 consecutive bytes, advancing by `i * 4` ensures non-overlapping word writes at offsets `0, 4, 8, 12, ...`.
  - In `m4_challenger2_stress_tests.rs`, `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` verifies that transferring a 1,280-byte sector (320 words) leaves Word 0 (`0x11223344`) uncorrupted, marks scanlines 0 through 7 dirty, and writes byte 1279 (`0xAB`). Output confirmed: `[*] Framebuffer multiword DMA stride and dirty tracking verified without corruption`.
- **Status**: **RESOLVED** (Pass).

### Finding 3 (Previously Major — Anti-Cheating & Ground-Truth Violation): Synthetic Guest Instruction Loop
- **Prior State**: `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt` injected a synthetic `Branch` self + `NoOp` loop into RAM at `Address(0o00005000)`.
- **Verified Fix in `vypyusrn`**:
  - The hand-assembled synthetic loop in RAM was deleted.
  - The test now loads authentic ROM `load_authentic_fep330_rom()`.
  - Verifies:
    1. Step budget execution (10 cycles) stopping with `StopReason::StepLimitReached` and cycle count 10.
    2. Concurrent external interruption via `InterruptHandle` on a background thread during continuous execution: stops with `StopReason::Interrupted`, CPU not marked halted, cycle count <= 20.
    3. Resumed execution up to cycle 21: reaches cycle 21 with `StopReason::StepLimitReached`, CPU active.
    4. Cycle 22 step: unhandled `MonitorForward` halts cleanly with error (`is_err()`).
  - Stepping test names were updated to reflect authentic 21-cycle progression to the monitor trap rather than claiming 50,000 / 100,000 cycles without halts.
- **Status**: **RESOLVED** (Pass).

### Finding 4 (Verified Clean): CallIndirect Positive Callee Validation & Deferred Call Frames
- **Verified Code**: `crates/xl1200-emu/src/cpu.rs:369-389`.
- **Mechanics**:
  - Follows up to 8 forwarding hops (`OneQForward`, `HeaderForward`, `ElementForward`), excluding `MonitorForward`.
  - Enforces positive callee check: `target_fn.tag() == CompiledFunction || EvenPc || OddPc || GenericFunction || tag_bits >= 0o60`.
  - `push_call_frame` is only invoked after `is_callee` is validated.
  - Non-callable targets immediately return `Err(format!("call-indirect-non-callable-target..."))`.
  - Adversarial test `test_challenge2_call_indirect_data_cell_stack_pollution_and_control_leak` passes, confirming zero stack pointer drift or control register state leakage.
- **Status**: **VERIFIED** (Pass).

### Finding 5 (Verified Clean): Uniform Array Type Safety in Setup1DArray
- **Verified Code**: `crates/xl1200-emu/src/cpu.rs:1071-1076`.
- **Mechanics**:
  - Reads operand via `self.read_operand(inst, bus)` without addressing-mode conditionals.
  - Validates `tag == DataType::Array || tag == DataType::String`.
  - Invalid types return `Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()))`.
  - Adversarial test `test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency` passes across all modes.
- **Status**: **VERIFIED** (Pass).

### Finding 6 (Verified Clean): Standardized ZONE31_VMA_BASE & Unified PMA Storage
- **Verified Code**: `crates/ivory-core/src/address.rs:24`, `crates/xl1200-emu/src/bus.rs:80-88, 131-210`.
- **Mechanics**:
  - `ZONE31_VMA_BASE = 0xF800_0000`. Octal typo `0o3700000000` is eliminated.
  - `normalize_pma(addr)` translates addresses `>= ZONE31_VMA_BASE` to `raw & 0x07FF_FFFF`.
  - All RAM reads, writes, and SCSI DMA accesses index into a single `HashMap<u32, Word>` using normalized 27-bit PMA.
  - Challenger tests `test_challenge1_octal_literal_underflow_typo_in_zone31_check`, `test_challenge4_ram_transparency_stale_read_on_zone31_after_pma_write`, `test_challenge4_ram_transparency_scsi_dma_to_zone31_read_desync`, and `test_challenge4_ram_transparency_dual_key_memory_inflation` all pass.
- **Status**: **VERIFIED** (Pass).

---

## Verified Claims Matrix

| Claim / Requirement | Verification Method | Status |
|---|---|:---:|
| 1. UART mock banner deletion & raw byte replacement | Code review (`m4_boot_integration_tests.rs:448-493`), grep search for mock string | **PASS** |
| 2. Framebuffer DMA stride advances by 4 bytes per word | Code review (`hw/mod.rs:230`) & `cargo test --test m4_challenger2_stress_tests test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` | **PASS** |
| 3. Synthetic `branch_self` loop removed from integration tests | Code review (`m4_boot_integration_tests.rs:576-638`), grep search for `branch_self` | **PASS** |
| 4. Positive callee validation in `CallIndirect` & deferred frame push | Code review (`cpu.rs:369-389`) & `cargo test --test m4_adversarial_challenger1_tests test_challenge2_call_indirect_data_cell_stack_pollution_and_control_leak` | **PASS** |
| 5. Uniform type validation in `Setup1DArray` across SP/FP/LP | Code review (`cpu.rs:1071-1076`) & `cargo test --test m4_adversarial_challenger1_tests test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency` | **PASS** |
| 6. `ZONE31_VMA_BASE` standardized to `0xF800_0000` & 27-bit PMA RAM coherence | Code review (`address.rs:24`, `bus.rs:80-88`) & `cargo test --test m4_adversarial_challenger1_tests test_challenge4_ram_transparency_stale_read_on_zone31_after_pma_write` | **PASS** |
| Workspace Build | `nix develop --command cargo build --workspace` | **PASS** (Clean) |
| M4 Boot Integration Test Suite | `nix develop --command cargo test --test m4_boot_integration_tests` | **PASS** (11/11) |
| Challenger 1 Adversarial Suite | `nix develop --command cargo test --test m4_adversarial_challenger1_tests` | **PASS** (17/17) |
| Challenger 2 Stress Suite | `nix develop --command cargo test --test m4_challenger2_stress_tests` | **PASS** (26/26) |
| Anti-Cheating Invariants Audit | `nix develop --command cargo test --test anti_cheating_audit_tests` | **PASS** (3/3) |
| Full Workspace Test Suite | `nix develop --command cargo test --workspace` | **PASS** (430+) |

---

## Adversarial Challenge & Stress Test Report

### Challenge 1: DMA Overwrite Corruption in Video Memory
- **Assumption Challenged**: SCSI DMA to Framebuffer PMA accurately transfers 1,280-byte sectors without byte overlap or data loss.
- **Attack Scenario**: Host or DMA subsystem writes 320 32-bit words starting at `FB_BASE_ADDR`. If `target_pma` advances by 1 byte instead of 4, each word clobbers 3 bytes of the previous word.
- **Stress Test**: `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` in `m4_challenger2_stress_tests.rs`.
- **Result**: `target_pma` now strides by `i * 4`. Word 0 is uncorrupted (`0x11223344`), scanlines 0–7 are marked dirty, and byte 1279 matches input (`0xAB`). **PASS**.

### Challenge 2: Integrity Breach via Fake String Assertion
- **Assumption Challenged**: Test assertions verify real hardware register behavior rather than checking hardcoded mock banners injected by host test code.
- **Attack Scenario**: Test injects `"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` into UART data register and asserts it in the TX buffer, simulating fake operating system boot output.
- **Stress Test**: Complete eradication of the string and verification that test transmits raw arbitrary bytes `[0x55, 0xAA, 0x0D, 0x0A]` while verifying RR0 status register bit flags (`Tx Buffer Empty`, `Rx Character Available`).
- **Result**: Zero instances of fake banner string exist. Z8530 status polling verified. **PASS**.

### Challenge 3: Synthetic Guest Code in Platform Verification
- **Assumption Challenged**: Debugger integration tests execute genuine firmware instruction streams rather than hand-assembled RAM loops.
- **Attack Scenario**: Creating an infinite `Branch` self loop in RAM to artificially test continuous execution and interrupt handling.
- **Stress Test**: `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt` loaded with authentic `rom.dump`. Step budget, concurrent `InterruptHandle::interrupt()`, and cycle limits verified against authentic ROM.
- **Result**: 100% authentic execution. **PASS**.

### Challenge 4: Memory Incoherence Between Zone 31 VMA and PMA
- **Assumption Challenged**: Reading memory via Zone 31 VMA (`0xF800_0000 + offset`) returns the latest value written via physical PMA (`offset`), and vice-versa.
- **Attack Scenario**: Dual-key hash map or mismatched base constants (`0o3700000000` vs `0xF800_0000`) leading to split-brain caching and stale reads during peripheral I/O.
- **Stress Test**: `test_challenge4_ram_transparency_stale_read_on_zone31_after_pma_write` and `test_c2_scsi_dma_zone31_vma_destination_coherence`.
- **Result**: Single map keyed by normalized 27-bit PMA ensures 100% coherence. **PASS**.

---

## Coverage Gaps & Next Steps (Milestone 5 Scope)

- **Autonomous Execution Past Cycle 22**:
  - In bare-metal ROM execution, Cycle 22 calls Word 3 (`*BOOT-STACK-SIZE*`, tag `DataType::MonitorForward`).
  - Ivory hardware raises a `MonitorTrap` on `MonitorForward`.
  - Halting cleanly at Cycle 22 with `call-indirect-non-callable-target` without corrupting stack pointer or control registers is the verified, correct intermediate state for Milestone 4.
  - Advancing beyond Cycle 22 to full FEP prompt interaction requires Milestone 5 initialization of trap vectors and loading of the `IFEP-Kernel` image from the virtual SCSI disk.

---

## Conclusion & Verdict

The work product committed in `vypyusrn` (`e5f40748`) satisfies all requirements, resolves all prior audit and review findings, adheres strictly to the Anti-Cheating & Ground-Truth Principle (`AGENTS.md §6`), and passes all 430+ workspace tests.

**Final Verdict**: **APPROVE**
