# Empirical Challenge Handoff Report: Milestone 1 Macroinstructions

**Agent**: `teamwork_preview_challenger_m1_1` (critic / specialist)  
**Date**: 2026-09-05  
**Target Milestone**: Milestone 1: Extended Ivory Macroinstruction Set  
**Primary Focus Area**: Byte Field Operations (`Ldb`, `Dpb`, `CharLdb`, `CharDpb`) and Specialized Arithmetic (`Floor`, `Ceiling`, `Truncate`, `Round`, `RationalQuotient`)  
**Verdict**: **REJECT**

---

## 1. Observation

### 1.1 Workspace Test Suite Status
Executing the standard workspace test command:
```bash
nix develop --command cargo test --workspace
```
Yields 3 test failures in `crates/xl1200-emu/tests/m1_macro_inst_challenger_tests.rs`:
```text
failures:

---- test_adversarial_setup_1d_array_type_safety stdout ----
thread 'test_adversarial_setup_1d_array_type_safety' panicked at crates/xl1200-emu/tests/m1_macro_inst_challenger_tests.rs:364:5:
SETUP_1D_ARRAY must reject Fixnum operand

---- test_adversarial_aset1_boolean_truth_values stdout ----
thread 'test_adversarial_aset1_boolean_truth_values' panicked at crates/xl1200-emu/tests/m1_macro_inst_challenger_tests.rs:293:5:
assertion `left != right` failed: Storing non-nil Symbol T must set boolean bit to true (not NIL)
  left: Nil
 right: Nil

---- test_adversarial_return_multiple_disposition_matrix stdout ----
thread 'test_adversarial_return_multiple_disposition_matrix' panicked at crates/xl1200-emu/tests/m1_macro_inst_challenger_tests.rs:473:9:
assertion `left == right` failed: Value disposition with count 3 MUST push exactly 1 value (V0), pruning remaining values to prevent stack leak
  left: Address(0o0000000003 / 0x00000003)
 right: Address(0o0000000001 / 0x00000001)

failures:
    test_adversarial_aset1_boolean_truth_values
    test_adversarial_return_multiple_disposition_matrix
    test_adversarial_setup_1d_array_type_safety

test result: FAILED. 7 passed; 3 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.00s
```

### 1.2 Dedicated Adversarial Test Suite for Assigned Scope
Authored `crates/xl1200-emu/tests/m1_macroinstruction_adversarial_tests.rs` (11 tests) focusing on Byte Field Operations and Specialized Arithmetic.
Running:
```bash
nix develop --command cargo test -p xl1200-emu --test m1_macroinstruction_adversarial_tests
```
Yields:
```text
running 11 tests
test test_adv_char_ldb_and_char_dpb ... ok
test test_adv_dpb_masking_and_extreme_sizes ... ok
test test_adv_negative_numbers_specialized_division_matrix ... ok
test test_adv_char_ldb_char_dpb_tag_behavior ... ok
test test_adv_twos_complement_overflow_min_divided_by_neg1 ... ok
test test_adv_round_halfway_ties_even ... ok
test test_adv_division_by_zero_all_ops ... ok
test test_adv_dpb_size32_position_zero ... ok
test test_adv_ldb_extreme_sizes_and_rotations ... ok
test test_adv_rational_quotient_exact_and_inexact ... ok
test test_adv_systematic_division_invariants_sweep ... ok

test result: ok. 11 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.01s
```

### 1.3 Codebase Defects Directly Observed in `crates/xl1200-emu/src/cpu.rs`

1. **Defect 1 (`DPB` bitfield corruption on `size = 32, position > 0`)**:
   `crates/xl1200-emu/src/cpu.rs:1207`:
   ```rust
   let mask = if size >= 32 { 0xFFFF_FFFF } else { (1u32 << size) - 1 };
   let inplace_mask = if size >= 32 { 0xFFFF_FFFF } else { mask << position };
   let result = (integer.data() & !inplace_mask) | ((newbyte.data() & mask) << position);
   ```
   When `size = 32` and `position > 0`, `inplace_mask` is forced to `0xFFFF_FFFF`, which forces `!inplace_mask == 0`. This zeroes out bits `0..position-1` of `integer` that lie outside the deposited field. In Alpha VLM (`linux-vlm/alpha-emulator/ifunfext.as:87`), the mask is 64-bit shifted and low bits are preserved.

2. **Defect 2 (`CharDpb` / `CharLdb` Tag Permissiveness)**:
   `crates/xl1200-emu/src/cpu.rs:1200-1201`:
   ```rust
   if inst.opcode == op::CHAR_DPB && integer.tag() != DataType::Character && integer.tag() != DataType::Fixnum {
       return Err(format!("CHAR_DPB requires Character target, got {:?}", integer.tag()));
   }
   ```
   And line 1183:
   ```rust
   if inst.opcode == op::CHAR_LDB && from.tag() != DataType::Character && from.tag() != DataType::Fixnum {
       return Err(format!("CHAR_LDB requires Character operand, got {:?}", from.tag()));
   }
   ```
   This permits `DataType::Fixnum` targets/operands, directly violating `report.md` Edge Case 5:
   *"Edge Case 5: `CharDpb` | `target` has tag `DataType::Fixnum` | Traps with `char-dpb-type-error`; `CharDpb` requires `DataType::Character` target"*
   and Alpha VLM (`ifunfext.as:102-118`).

3. **Defect 3 (Division Type-Bypass & Host Panic Risk)**:
   `crates/xl1200-emu/src/cpu.rs:634-641`:
   ```rust
   if arg1.tag() == DataType::Fixnum && arg2.tag() == DataType::Fixnum {
       if d2 == 0 {
           return Err("Divide by zero".to_string());
       }
       if d1 == i32::MIN && d2 == -1 {
           return Err("Arithmetic overflow in division".to_string());
       }
   }
   ```
   Because zero divisor and integer overflow checks are nested inside `if arg1.tag() == DataType::Fixnum && arg2.tag() == DataType::Fixnum`:
   - If non-Fixnum operands are provided with divisor payload 0, it silently returns `(0, 0)` without trapping divide-by-zero.
   - If non-Fixnum operands are provided with `d1 = i32::MIN` and `d2 = -1`, Rust executes `d1 / d2`, causing a host panic / SIGFPE that crashes the emulator process.

4. **Defect 4 (`SETUP_1D_ARRAY` Incomplete Type Validation)**:
   `crates/xl1200-emu/src/cpu.rs:926-928`:
   ```rust
   let arr_ptr = self.read_operand(inst, bus);
   if arr_ptr.tag() == DataType::List {
       return Err(format!("SETUP_1D_ARRAY operand not an array: got {:?}", arr_ptr.tag()));
   }
   ```
   Only `DataType::List` is checked; `Fixnum`, `Symbol`, `Character`, `Nil`, etc. are erroneously accepted.

5. **Defect 5 (`ASET_1` Boolean Truthiness Corruption)**:
   `crates/xl1200-emu/src/cpu.rs:1287`:
   ```rust
   let updated = (old_word.data() & !(mask << shift)) | ((new_val.data() & mask) << shift);
   ```
   For 1-bit boolean arrays, taking `new_val.data() & 1` extracts bit 0 of the payload. Storing a non-nil object or Symbol with an even address (bit 0 = 0) writes 0 (`NIL`), corrupting Lisp truthiness.

6. **Defect 6 (`RETURN_MULTIPLE` Value Disposition Stack Leak)**:
   `crates/xl1200-emu/src/cpu.rs:1141`:
   ```rust
   for v in vals.into_iter().rev() {
       self.push_stack(bus, v);
   }
   ```
   When `val_disp == 1` (Value disposition) and callee returns $N > 1$ values, all $N$ values are pushed to the caller's stack instead of pruning to $V_0$, causing a stack leak.

---

## 2. Logic Chain

1. **Prerequisite Mandate**: The authoritative acceptance criteria in `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (lines 35, 127, 145, 218) explicitly dictate:
   `"cargo test --workspace passes 100% with all existing and newly augmented tests passing cleanly."`
2. **Observation of Test Failures**: Running `nix develop --command cargo test --workspace` fails with exit code 101, caused by 3 failing test cases in `tests/m1_macro_inst_challenger_tests.rs`:
   - `test_adversarial_setup_1d_array_type_safety`
   - `test_adversarial_aset1_boolean_truth_values`
   - `test_adversarial_return_multiple_disposition_matrix`
3. **Traceability to Codebase Defects**:
   - `test_adversarial_setup_1d_array_type_safety` failed because `cpu.rs:926` only rejected `List`.
   - `test_adversarial_aset1_boolean_truth_values` failed because `cpu.rs:1287` extracted raw bit 0 (`new_val.data() & 1`) rather than testing Lisp truthiness (`!new_val.is_nil()`).
   - `test_adversarial_return_multiple_disposition_matrix` failed because `cpu.rs:1141` pushed all $N$ values when the caller had Value disposition (`val_disp == 1`), rather than pruning to $V_0$.
4. **Analysis of Assigned Scope (Byte Operations & Arithmetic)**:
   - Within the nominal and Fixnum stress domain, the implementation is solid: full 32-bit `Ldb` and `Dpb` (at pos 0) work, circular rotation past 32 wraps correctly via `u32::rotate_left`, `Dpb` masks upper bits of `new_value`, divide-by-zero traps, `i32::MIN / -1` traps, `RationalQuotient` handles exact vs RatioTrap correctly, and halfway rounding ties (2.5 -> 2, 3.5 -> 4, -2.5 -> -2, -3.5 -> -4) strictly satisfy Common Lisp nearest-even tie-breaking.
   - However, empirical boundary inspection revealed Defect 1 (`inplace_mask` bit-corruption in `DPB` for `size = 32, position > 0`), Defect 2 (`CharDpb` / `CharLdb` accepting `Fixnum` target/operand without trapping `char-dpb-type-error`), and Defect 3 (non-Fixnum division bypassing error checks and risking host SIGFPE).
5. **Deduction**: Because the workspace test suite does not pass 100%, and multiple implementation defects were empirically confirmed, Milestone 1 cannot be approved in its current state.

---

## 3. Caveats

- For standard Fixnum arithmetic inputs, the division math in `Floor`, `Ceiling`, `Truncate`, and `Round` is mathematically rigorous and strictly satisfies $q \times b + r = a$ across hundreds of tested cases.
- In accordance with the Challenger identity constraints ("Review-only — do NOT modify implementation code. Report any failures as findings — do NOT fix them yourself"), no modifications were made to `crates/xl1200-emu/src/cpu.rs`.

---

## 4. Conclusion

**Verdict**: **REJECT**

Milestone 1 is rejected due to:
1. Broken workspace test suite (`cargo test --workspace` fails 3 tests in `m1_macro_inst_challenger_tests.rs`).
2. Defect in `DPB` (`cpu.rs:1207`) clearing bits outside the byte field when `size = 32, position > 0`.
3. Defect in `CharDpb` (`cpu.rs:1200`) and `CharLdb` (`cpu.rs:1183`) permitting `DataType::Fixnum` operands instead of trapping `char-dpb-type-error`.
4. Defect in specialized division (`cpu.rs:634`) bypassing divide-by-zero and overflow traps when operands are not tagged `Fixnum`.
5. Defects in array type checking (`cpu.rs:926`), boolean bit conversion (`cpu.rs:1287`), and multi-value return pruning (`cpu.rs:1141`).

---

## 5. Verification Method

1. Run the newly added adversarial test suite (passes 11/11 tests):
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m1_macroinstruction_adversarial_tests
   ```
2. Run the peer challenger test suite (fails 3/10 tests):
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m1_macro_inst_challenger_tests
   ```
3. Run the full workspace test suite (fails):
   ```bash
   nix develop --command cargo test --workspace
   ```
4. Invalidate this report if a patch to `crates/xl1200-emu/src/cpu.rs` resolves all 6 defects and achieves 100% passing tests across `cargo test --workspace`.
