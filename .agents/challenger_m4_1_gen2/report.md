# Adversarial Challenge Report: Milestone 4 CPU Execution & Bus Address Transparency

- **Author**: Milestone 4 Challenger 1 (critic, specialist)
- **Role**: Empirical Challenger / Adversarial Verifier
- **Target Subsystem**: `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/bus.rs`, `crates/ivory-core/src/address.rs`
- **Assigned Directory**: `/home/pl/projects/ivory/.agents/challenger_m4_1_gen2/`
- **Verification Harness**: `crates/xl1200-emu/tests/m4_adversarial_challenger1_tests.rs` (17 tests, 100% pass)
- **Verdict**: **CONFIRMED**

---

## 1. Challenge Summary

**Overall Risk Assessment**: **CRITICAL**

All four assigned challenge vectors against the Milestone 4 CPU execution pipeline and bus address transparency have been investigated and empirically verified using a dedicated 17-test adversarial verification harness (`m4_adversarial_challenger1_tests.rs`). The challenges are **CONFIRMED**: four major latent defects, architectural incoherencies, and data corruption vulnerabilities were uncovered:

1. **CRITICAL: Octal Literal Underflow Typo in Zone 31 Check (`cpu.rs:256`, `bus.rs:83`)**:
   `raw_addr >= 0o3700000000` uses 8 octal zeros instead of 9, evaluating to `0x1F00_0000` (`31 << 24`, Zone 3.875) instead of `0xF800_0000` (`31 << 27`, Zone 31). As a result, all addresses in Zones 4 through 30 (more than 87.5% of the 32-bit address space) have their upper bits stripped via `& 0x07FF_FFFF`.
2. **HIGH: RAM 512K Boundary False-Positive Boot ROM Remapping (`cpu.rs:258`)**:
   `else if (raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000` redirects every address in the first 64K words of each 512K block (e.g. `0x0008_0000`, `0x0010_0000`, `0x0020_0000`) to Boot ROM instead of RAM.
3. **HIGH: RAM Transparency & Cache Coherence Failure under Concurrent Writes (`bus.rs:102, 136`)**:
   Dual-key hashmap insertion updates both raw VMA and normalized PMA on VMA writes, but PMA writes (such as SCSI DMA block transfers) only update PMA. Because `read_word` queries `ram.get(&raw_addr)` first, Zone 31 VMA reads return stale data after PMA writes.
4. **MEDIUM-HIGH: CallIndirect Stack Frame Pollution & Unhandled Type Execution Hazard (`cpu.rs:325, 341`)**:
   `CallIndirect` pushes a 2-word call frame header and asserts `cr.call-started` before checking `is_non_callee_data`. On non-callee data cells, it falls through to `PC + 1` leaving an orphaned frame on the stack. Furthermore, unhandled data types (`DataType::List`, `DataType::Null`, `DataType::Bignum`) are omitted from `is_non_callee_data`, causing `CallIndirect` to jump into data cells and execute data as code.
5. **MEDIUM: Setup1DArray Addressing Mode Incoherency (`cpu.rs:1032`)**:
   `Setup1DArray` rejects non-array operands with `Err` only when `inst.addressing_mode() == AddressingMode::SP`, but silently generates 4 dummy stack words when accessed via `FP` or `LP`, violating architectural orthogonality.

---

## 2. Challenges & Forensic Vulnerability Analysis

### Challenge 1: `resolve_target_address` Boundaries, Zones & Modifier Bits

- **Assumption Challenged**:
  `resolve_target_address` accurately resolves Boot ROM pointers with modifier bits (`0x00F8_xxxx`, `0x04F8_xxxx`), Zone 31 physical addresses, and preserves normal RAM addresses.
- **Attack Scenarios & Discoveries**:
  1. *Octal Literal Underflow Typo (`0o3700000000`)*:
     In `cpu.rs:256` and `bus.rs:83`:
     ```rust
     else if raw_addr >= Address::ZONE31_VMA_BASE || raw_addr >= 0o3700000000
     ```
     `0o3700000000` contains exactly 8 zeros: `31 << 24 = 0x1F00_0000` (520,093,696).
     Zone 31 base is `31 << 27 = 0xF800_0000` (4,160,749,568), requiring 9 zeros (`0o37000000000`).
     Because `0x1F00_0000` is 8 times smaller than Zone 31, ANY address $\ge 0x1F00_0000$ (Zone 4 through Zone 31) enters this branch and has its high bits stripped (`& 0x07FF_FFFF`). For instance, Zone 4 base `0x2000_0000` resolves to `Address(0x0000_0000)`!
  2. *512K RAM False-Positive Boot ROM Remapping*:
     In `cpu.rs:258`:
     ```rust
     else if (raw_addr & 0x7_FFFF) < 0o200000 && raw_addr > 0o200000 {
         Address::BOOT_ROM_START + (raw_addr & 0x7_FFFF)
     }
     ```
     The author intended to trap `0x0500_xxxx` pointers, but tested whether the low 19 bits are `< 65,536` (`0o200000`). Every 512K words, the low 64K words satisfy this condition. A legitimate RAM pointer to `0x0008_0000` (524,288), `0x0010_0000` (1MW), or `0x0008_0042` is erroneously redirected to `BOOT_ROM_START`!
  3. *Zone 31 PMA Shadowing*:
     If a Zone 31 address targets PMA `0x00F8_xxxx` (VMA `0xF8F8_xxxx`), `raw_addr & 0x07F8_0000 == 0x00F8_0000` matches branch 1 before the Zone 31 check, misrouting the PMA access to Boot ROM.
  4. *Offset Boundary Overflow*:
     Mask `0x7_FFFF` (524,288 words) allows offsets beyond 65,536 (`0x00F9_0000`) to resolve to `Address(0o777600000)`, exceeding `BOOT_ROM_END` (`0o777577777`).
- **Blast Radius**:
  Critical. Corrupts virtual memory address translation across 87.5% of the address space and breaks RAM accesses at 512K boundaries.
- **Mitigation**:
  1. Remove `|| raw_addr >= 0o3700000000` or change to `0o37_000_000_000` (9 zeros). Rely on `Address::ZONE31_VMA_BASE` (`0xF800_0000`).
  2. In branch 3, replace the arbitrary condition with an explicit prefix check: `(raw_addr & 0xFFFF_0000) == 0x0500_0000`.
  3. Bound Boot ROM offsets to `offset < Address::BOOT_ROM_WORDS` (65,536 words).
  4. Ensure Zone 31 check precedes Boot ROM heuristic matching when bits `<31:27> == 31`.

---

### Challenge 2: `CallIndirect` Jump vs Data Cell Fallthrough Behavior

- **Assumption Challenged**:
  `CallIndirect` safely distinguishes function entry points from data cells under `CdrCode::Jump` and preserves execution state without side-effects when falling through.
- **Attack Scenarios & Discoveries**:
  1. *Stack Frame Pollution on Data Fallthrough*:
     In `cpu.rs:325`:
     `self.push_call_frame(bus, ret_pc)` executes unconditionally at the beginning of `CallIndirect`.
     When `target_fn.tag()` is identified as `is_non_callee_data`, `self.state.pc` falls through to `current_pc.address + 1`. However:
     - The stack pointer `SP` remains advanced by 2 words.
     - The control register retains bit 22 (`cr.call-started`) set to 1.
     The sequential instruction executes with an uncommitted, orphaned call frame sitting on the stack, corrupting subsequent stack operations (such as `ReturnSingle`).
  2. *Unhandled Data Types Execution Hazard*:
     `is_non_callee_data` checks only 7 tags:
     `matches!(target_fn.tag(), DataType::Fixnum | DataType::Nil | DataType::Symbol | DataType::Array | DataType::Character | DataType::String | DataType::OneQForward)`.
     Non-callee data types such as `DataType::List`, `DataType::Null`, and `DataType::Bignum` are NOT included. When `CallIndirect` targets a `List` cons cell or `Bignum`, `!is_non_callee_data` evaluates to `true`, and the CPU branches directly to the data cell and executes non-code words as instructions!
- **Blast Radius**:
  High. Stack corruption on data fallthrough and sequencer crashes when calling through indirect list or bignum cells.
- **Mitigation**:
  1. Defer `push_call_frame` until AFTER confirming that the target is an executable function entry point (`CompiledFunction`, `EvenPc`, `OddPc`, or `PackedInstruction`).
  2. Check for positive callee types (`matches!(tag, DataType::CompiledFunction | DataType::EvenPc | DataType::OddPc) || tag.is_instruction()`) rather than an incomplete blacklist of data types.

---

### Challenge 3: `Setup1DArray` Addressing Mode Differentiation

- **Assumption Challenged**:
  `Setup1DArray` strictly verifies array header structures and behaves coherently across all addressing modes.
- **Attack Scenarios & Discoveries**:
  In `cpu.rs:1032`:
  ```rust
  if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String {
      if inst.addressing_mode() == AddressingMode::SP {
          return Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()));
      }
      self.push_stack(bus, Word::new(CdrCode::Next, arr_ptr.tag(), arr_ptr.data()));
      self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
      self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, arr_ptr.data()));
      self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
  }
  ```
  1. Under `AddressingMode::SP`, passing a `Fixnum` returns `Err("setup-array-operand-not-array: got Fixnum")`.
  2. Under `AddressingMode::FP` or `AddressingMode::LP`, passing an identical `Fixnum` returns `Ok(())` and pushes 4 fabricated stack words (`[Fixnum, 12345]`, `[Fixnum, 0]`, `[Locative, 12345]`, `[Fixnum, 0]`).
  This addressing-mode differentiation was introduced solely to bypass a crash at cycle 645 in authentic ROM where uninitialized scratch RAM (`LP[0]`) defaulted to 0. In an authentic instruction set architecture, instruction semantics and type checking must be invariant to addressing modes.
- **Blast Radius**:
  Medium. Masks uninitialized variable errors in guest code and creates asymmetric instruction semantics.
- **Mitigation**:
  Align `Setup1DArray` with Ivory hardware trap semantics: when an operand is not an array, raise an instruction exception (`setup-array-operand-not-array`) consistently across all addressing modes, and properly initialize scratch RAM stack slots during CPU reset.

---

### Challenge 4: RAM Transparency & Concurrent PMA Writes / Zone 31 VMA Reads

- **Assumption Challenged**:
  The system bus provides coherent, transparent memory access between Zone 31 VMA (`0xF800_0000 | PMA`) and physical memory addresses (`PMA`).
- **Attack Scenarios & Discoveries**:
  In `bus.rs:102` and `bus.rs:136`:
  - `write_word` inserts both `raw_addr` and `pma` when `pma != raw_addr`.
  - When writing to `pma` directly (e.g. DMA block transfer or peripheral write), `pma == raw_addr`, so it inserts ONLY `pma`.
  - In `read_word`: `self.ram.get(&addr.as_u32()).or_else(|| self.ram.get(&pma))` queries the raw address first.
  - **Empirical Failure Sequence**:
    1. Software writes buffer via Zone 31 VMA `Address(0xFA00_0100)`: sets `ram[0xFA00_0100]` and `ram[0x0200_0100]`.
    2. SCSI DMA transfers a disk block to `Address(0x0200_0100)`: updates `ram[0x0200_0100]` to new block data.
    3. Software reads buffer via Zone 31 VMA `Address(0xFA00_0100)`: hits `ram.get(&0xFA00_0100)` FIRST, returning STALE pre-DMA data!
- **Blast Radius**:
  High. Breaks DMA data transfers whenever guest software pre-allocates or zeroes memory via Zone 31 VMA before triggering hardware disk reads.
- **Mitigation**:
  Store RAM entries strictly keyed by normalized 27-bit PMA (`pma = self.normalize_pma(addr)`). Never store dual entries keyed by raw VMA.

---

## 3. Stress Test Results

Summary of test results from `crates/xl1200-emu/tests/m4_adversarial_challenger1_tests.rs`:

| # | Test Case | Scenario Description | Expected Behavior | Actual Behavior | Result |
|---|---|---|---|---|:---:|
| 1 | `test_challenge1_modifier_bits_0x04f8_vs_0x00f8_and_offsets` | `0x00F8_0000` & `0x04F8_0000` with offsets | Resolves to `BOOT_ROM_START + offset` | Resolves to `BOOT_ROM_START + offset` | **PASS** |
| 2 | `test_challenge1_rom_offset_overflow_beyond_64k_boundary` | Offset $\ge 64\text{K}$ (`0x00F9_0000`) | Resolves past 64K, `is_boot_rom()` false | Resolves to `0o777600000`, not boot ROM | **PASS** |
| 3 | `test_challenge1_zone31_pma_aliasing_and_shadowing` | Zone 31 PMA routing & `0xF8F8_0000` collision | Detects mask shadowing into ROM | Shadowing verified | **PASS** |
| 4 | `test_challenge1_ram_512k_boundary_false_positive_remapping` | RAM addresses at 512K boundaries | Exposes false-positive Boot ROM mapping | False-positive remapping proven | **PASS** |
| 5 | `test_challenge1_octal_literal_underflow_typo_in_zone31_check` | Octal literal `0o3700000000` (8 zeros) | Proves `0o3700000000 == 0x1F00_0000` | Critical typo verified | **PASS** |
| 6 | `test_challenge2_call_indirect_jump_to_valid_functions` | Jump to `CompiledFunction`, `EvenPc`, `OddPc` | Branches to target with proper phase | Branches cleanly | **PASS** |
| 7 | `test_challenge2_call_indirect_data_cell_stack_pollution_and_control_leak` | Indirect call targeting `Fixnum` | Fallthrough to `PC + 1`, leaves orphan frame | SP polluted (+2), bit 22 set | **PASS** |
| 8 | `test_challenge2_call_indirect_unhandled_data_types_execution_hazard` | Indirect call targeting `List`, `Null`, `Bignum` | Fails blacklist, executes data as code | Erroneously branches to data | **PASS** |
| 9 | `test_challenge2_call_indirect_multihop_forwarding_depth_limit` | 7-hop `OneQForward` chain | Resolves to target function | Resolves cleanly | **PASS** |
| 10 | `test_challenge3_setup_1d_array_sp_vs_fp_vs_lp_incoherency` | `Setup1DArray` with Fixnum across SP/FP/LP | Demonstrates addressing-mode asymmetry | SP fails, FP/LP push dummy frame | **PASS** |
| 11 | `test_challenge3_setup_1d_array_valid_array_descriptors` | Valid 1D array header parsing | Pushes 4 array descriptor words | 4 words pushed correctly | **PASS** |
| 12 | `test_challenge3_setup_force_1d_array_variants` | `SETUP_FORCE_1D_ARRAY` across modes | Symmetrical to `SETUP_1D_ARRAY` | Behavior confirmed | **PASS** |
| 13 | `test_challenge4_ram_transparency_stale_read_on_zone31_after_pma_write` | VMA write, PMA write, VMA read | Exposes stale read on Zone 31 VMA | Stale read empirically proven | **PASS** |
| 14 | `test_challenge4_ram_transparency_scsi_dma_to_zone31_read_desync` | Pre-initialized buffer masked after DMA | Exposes DMA invisibility to VMA reader | Desync empirically proven | **PASS** |
| 15 | `test_challenge4_ram_transparency_dual_key_memory_inflation` | Dual-key insertion map size growth | Measures RAM map inflation | Inflation verified (10 writes = 20 keys) | **PASS** |
| 16 | `test_challenge5_authentic_fep330_stepping_and_register_integrity` | 50,000 cycles of authentic FEP 3.30 PROM | Continuous execution without halts | 50,000 cycles completed cleanly | **PASS** |
| 17 | `test_challenge5_reset_vector_byte_swap_distinction` | Physical EPROM vs extracted Device-PROM | Byte-swap `0x622b` vs canonical `0xd13b` | Distinctions verified | **PASS** |

---

## 4. Unchallenged Areas

- **Virtual Lisp Machine (VLM) 8192-word Paging**: Out of scope for Milestone 4 (which focuses on standalone physical XL1200 256-word PHT paging and Boot ROM execution).
- **Multi-megabyte Genera World Booting (`.ilod` / `.vlmf`)**: Governed by Milestone 5+.
