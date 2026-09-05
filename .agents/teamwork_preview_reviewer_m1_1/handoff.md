# Handoff Report: Milestone 1 Extended Ivory Macroinstructions Review

**Agent**: `teamwork_preview_reviewer_m1_1` (reviewer, critic)  
**Date**: 2026-09-05  
**Target Milestone**: Milestone 1 (Extended Ivory Macroinstructions)  
**Parent Conversation ID**: `21e1df90-4b98-4fb9-8a47-3eed6d1f3a73`  
**Verdict**: **REQUEST_CHANGES**

---

## 1. Observation

1. **Test Suite Execution**:
   - Running `nix develop --command cargo test --workspace` passed 100% across all 12 test binaries with 0 errors:
     - `tests/macroinstruction_tests.rs`: 14 passed; 0 failed.
   - Running `nix develop --command cargo check --workspace` exited with code 0 and zero warnings.

2. **Source Code Observations in `crates/xl1200-emu/src/cpu.rs`**:
   - **`RETURN_MULTIPLE` (`op::RETURN_MULTIPLE`, 0o104)** (lines 1137–1145):
     ```rust
     if val_disp != 0 {
         if count == 0 && val_disp == 1 {
             self.push_stack(bus, Word::new(CdrCode::Next, DataType::Nil, 0));
         } else {
             for v in vals.into_iter().rev() {
                 self.push_stack(bus, v);
             }
         }
     }
     ```
     When `val_disp == 1` (`ValueDispositionValue`), if `count > 1`, all `count` values are pushed onto the caller's stack in reverse order.
     When `val_disp == 3` (`ValueDispositionMultiple`), the values are pushed, but no Fixnum word containing count $N$ is pushed on top of the stack.
   - **`SETUP_1D_ARRAY` (`op::SETUP_1D_ARRAY`, 0o003)** (lines 924–928):
     ```rust
     op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
         let arr_ptr = self.read_operand(inst, bus);
         if arr_ptr.tag() == DataType::List {
             return Err(format!("SETUP_1D_ARRAY operand not an array: got {:?}", arr_ptr.tag()));
         }
     ```
     The type check only tests `arr_ptr.tag() == DataType::List`. Non-array types such as `DataType::Fixnum`, `DataType::Character`, `DataType::Symbol`, and `DataType::Null` are accepted without rejection.
   - **Specialized Division Arithmetic (`FLOOR`, `CEILING`, `TRUNCATE`, `ROUND`)** (lines 634–641):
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
     If either `arg1` or `arg2` has a non-Fixnum tag (e.g. `DataType::Null`, `DataType::List`), the zero-divisor and overflow guards are bypassed. If `d1 == i32::MIN` and `d2 == -1`, line 647 executes `(d1 / d2, d1 % d2)` which causes an unhandled panic in Rust debug mode (`attempt to divide with overflow`).
   - **`RATIONAL_QUOTIENT` (`op::RATIONAL_QUOTIENT`, 0o211)** (lines 696–712):
     Contains no operand tag validation whatsoever, operating directly on arbitrary word payloads.
   - **`AREF_1` / `ASET_1` / `ALOC_1`** (lines 1256–1260, 1290–1293, 1313–1314):
     If `header.tag() != DataType::HeaderI`, execution falls through to an unchecked memory read/write at `array_word.data() + 1 + index`, completely bypassing bounds validation.
   - **`CHAR_DPB` (`op::CHAR_DPB`, 0o371)** (lines 1200–1202):
     ```rust
     if inst.opcode == op::CHAR_DPB && integer.tag() != DataType::Character && integer.tag() != DataType::Fixnum {
     ```
     Permits `integer.tag() == DataType::Fixnum`, contradicting OpenGenera `ifunfext.as` and `report.md` Edge Case 5 which require `DataType::Character`.

3. **Test Suite Observations in `crates/xl1200-emu/tests/macroinstruction_tests.rs`**:
   - `test_return_multiple_disposition_matrix` (lines 391–451):
     - Case 1 (`val_disp = 3`, 3 values): Asserts `cpu.state.sp == initial_sp + 3` (expecting only 3 values and omitting the count $N$ assertion).
     - Case 2 (`val_disp = 1`): Only tests `count == 0` (returning NIL). It does NOT test returning $N > 1$ values under `val_disp = 1`.
   - `test_setup_1d_array_contract` (lines 328–332):
     - Only tests passing `DataType::List`, aligning with the narrow `tag == DataType::List` implementation in `cpu.rs`.

4. **Authoritative Specifications**:
   - `report.md` lines 229–236:
     - `ValueDispositionValue` (1): "If $N \ge 1$: Pushes $V_0$ (with CDR code cleared to `CdrNext`) to caller's stack."
     - `ValueDispositionMultiple` (3): "Copies all $N$ values $V_0 \dots V_{N-1}$ to caller's stack. Pushes Fixnum $N$ on top of stack (`(stack-push-fixnum N)`)."
   - OpenGenera 2.0 Alpha VLM `linux-vlm/alpha-emulator/ifunfcal.as`:
     - Lines 128–130:
       ```lisp
       (comment "arg4 -2=effect -1=value 0=return 1=multiple")
       (BEQ arg4 returnmultiplereturn)
     (label returnmultiplemultiple)
       (stack-push-fixnum arg1 t1 "push the MV return count")
       ```
     - Lines 143–149:
       ```lisp
     (label returnmultiplesingle)
       (stack-read arg3 arg3)
       ...
       (BR zero returncommontail)
       ```
       (Only extracts primary value $V_0$ at `arg3` and discards remaining values).

---

## 2. Logic Chain

1. From Observation 4 (`report.md` and `ifunfcal.as`), the caller-callee calling convention for Ivory defines two strict contracts for multi-value returns:
   - When a caller requests a single value (`ValueDispositionValue`, 1), any excess values returned by a function must be discarded, and only $V_0$ is pushed onto the caller's stack.
   - When a caller requests multiple values (`ValueDispositionMultiple`, 3), the $N$ values are pushed, followed by Fixnum $N$ on top of the stack, allowing downstream instructions like `TakeValues` (0o106) to inspect the count.
2. From Observation 2 (`cpu.rs:1137-1145`), `RETURN_MULTIPLE` pushes all $N$ values when `val_disp == 1` and does not push Fixnum $N$ when `val_disp == 3`.
3. In `val_disp == 1`, returning 3 values causes the caller's stack pointer to be offset by 2 extra words, and the caller reading TOS receives $V_2$ instead of primary value $V_0$. This corrupts the caller frame.
4. In `val_disp == 3`, omitting Fixnum $N$ prevents multiple-value receivers from operating correctly.
5. From Observation 3, the unit tests in `macroinstruction_tests.rs` selectively asserted the buggy behavior (asserting `initial_sp + 3` instead of `initial_sp + 4`) and omitted testing $N > 1$ under `val_disp == 1`. This constitutes a self-certifying test that masked the defect.
6. From Observation 2 (`cpu.rs:926-928`), `SETUP_1D_ARRAY` only checks `arr_ptr.tag() == DataType::List` instead of validating that `arr_ptr` has an array tag (`DataType::Array`, `DataType::String`, `DataType::Locative`), which was similarly masked by a unit test only passing `DataType::List`.
7. From Observation 2 (`cpu.rs:634-641`), division operations guard zero/overflow checks behind `arg1.tag() == DataType::Fixnum && arg2.tag() == DataType::Fixnum`, allowing non-Fixnum operands to cause integer division panics (`i32::MIN / -1`) or unhandled behavior.
8. Therefore, the implementation contains critical behavioral errors and integrity gaps that require remediation before Milestone 1 can be accepted.

---

## 3. Caveats

- Full multi-frame stack unwinding with active cleanup handlers (`handleframecleanup`) was not exercised, as complex exception handlers are part of the Genera OS substrate.
- Multidimensional and displaced arrays (`ArrayLongPrefixBit == 1`) were noted by the worker as simplified to 1D linear access, which is acceptable for Milestone 1 scope.

---

## 4. Conclusion & Verdict

**Verdict**: **REQUEST_CHANGES**

Milestone 1 implements all 19 macroinstructions and successfully builds and runs existing regression tests. However, changes are requested due to:
1. **Critical Stack Frame Corruption in `RETURN_MULTIPLE`**:
   - `val_disp == 1` must push only $V_0$ when $N \ge 1$ (and NIL when $N == 0$), discarding remaining values.
   - `val_disp == 3` must push all $N$ values and then push Fixnum $N$ on top of the stack.
2. **Incomplete Type Validation in `SETUP_1D_ARRAY`**:
   - Must reject all non-array types (not just `DataType::List`), enforcing `arr_ptr.tag() == DataType::Array || arr_ptr.tag() == DataType::String || arr_ptr.tag() == DataType::Locative`.
3. **Missing Tag Validation & Potential Panics in Specialized Division**:
   - `FLOOR`, `CEILING`, `TRUNCATE`, `ROUND`, and `RATIONAL_QUOTIENT` must validate that operands are Fixnums and trap `NumericTypeException` on non-numeric tags, preventing runtime division panics.
4. **Unchecked Array Access on Non-HeaderI in `AREF_1` / `ASET_1` / `ALOC_1`**:
   - Must trap or return an error if `header.tag() != DataType::HeaderI` rather than performing unbounded physical memory reads/writes.
5. **`CHAR_DPB` Target Tag Validation**:
   - Must reject `DataType::Fixnum` target and require `DataType::Character`.
6. **Test Augmentation**:
   - Update `macroinstruction_tests.rs` to assert Fixnum $N$ on TOS for `val_disp == 3`, assert that only $V_0$ is returned for `val_disp == 1` with $N > 1$, and test `SETUP_1D_ARRAY` rejection of `DataType::Fixnum`.

---

## 5. Quality Review & Adversarial Challenge Report

### Quality Review Summary

**Verdict**: REQUEST_CHANGES

### Findings

#### [Critical] Finding 1: `RETURN_MULTIPLE` Violates Value Disposition Stack Contract & Self-Certifying Test
- **Where**: `crates/xl1200-emu/src/cpu.rs:1137–1145` and `crates/xl1200-emu/tests/macroinstruction_tests.rs:413–419`
- **Why**: Under `val_disp == 1`, callee pushes all $N$ values instead of $V_0$, corrupting caller SP and returning the wrong value at TOS. Under `val_disp == 3`, Fixnum $N$ is omitted.
- **Suggestion**:
  - For `val_disp == 1`: if $count == 0$, push NIL; if $count \ge 1$, push $V_0$ (i.e. `vals.last()`).
  - For `val_disp == 3`: push all $V_0 \dots V_{N-1}$ (i.e. `for v in vals.into_iter().rev()`), then push `Word::new(CdrCode::Next, DataType::Fixnum, count as u32)`.
  - Update `macroinstruction_tests.rs` to verify both cases accurately.

#### [Major] Finding 2: `SETUP_1D_ARRAY` Incomplete Type Validation
- **Where**: `crates/xl1200-emu/src/cpu.rs:926–928`
- **Why**: Checks only `arr_ptr.tag() == DataType::List`. Non-array types like `Fixnum` or `Symbol` are improperly treated as array pointers.
- **Suggestion**: Check `if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String && arr_ptr.tag() != DataType::Locative { return Err(...); }`.

#### [Major] Finding 3: Division Math Non-Fixnum Panic and Missing Type Checking
- **Where**: `crates/xl1200-emu/src/cpu.rs:634–641, 696–708`
- **Why**: Zero-divisor and overflow checks only fire if both tags are Fixnum. Non-Fixnum operands bypass checks and trigger Rust debug panics on `i32::MIN / -1`, or perform bogus math on pointers.
- **Suggestion**: Require `arg1.tag() == DataType::Fixnum && arg2.tag() == DataType::Fixnum`, returning `Err("NumericTypeException")` otherwise.

#### [Major] Finding 4: Bypassing Bounds Checking on Non-HeaderI in Array Ops
- **Where**: `crates/xl1200-emu/src/cpu.rs:1256–1260, 1290–1293, 1313–1314`
- **Why**: If `header.tag() != DataType::HeaderI`, `AREF_1`, `ASET_1`, and `ALOC_1` fall back to unchecked reads and writes to `array_word.data() + 1 + index`.
- **Suggestion**: Return an error if `header.tag() != DataType::HeaderI`.

#### [Minor] Finding 5: `CHAR_DPB` Target Allows Fixnum
- **Where**: `crates/xl1200-emu/src/cpu.rs:1200–1202`
- **Why**: Allows `integer.tag() == DataType::Fixnum`, but `CHAR_DPB` target must be `DataType::Character`.
- **Suggestion**: Require `integer.tag() == DataType::Character`.

### Adversarial Challenge Summary

**Overall Risk Assessment**: HIGH (due to stack frame corruption and panic potentials).

### Stress Test Scenarios & Results

| Scenario | Expected Behavior | Observed Behavior | Status |
|:---|:---|:---|:---:|
| `RETURN_MULTIPLE(3)` with `val_disp == 1` | Stack pushed with only $V_0$; SP increases by 1 | Pushes $V_0, V_1, V_2$; SP increases by 3; TOS is $V_2$ | **FAIL** |
| `RETURN_MULTIPLE(3)` with `val_disp == 3` | Stack pushed with $V_0, V_1, V_2, 3$; TOS is Fixnum 3 | Pushes $V_0, V_1, V_2$; TOS is $V_2$ (no count) | **FAIL** |
| `SETUP_1D_ARRAY` with `DataType::Fixnum` | Traps operand not an array | Accepts Fixnum and reads memory address | **FAIL** |
| `TRUNCATE(i32::MIN, -1)` with non-Fixnum tag | Traps `NumericTypeException` | Panics with integer division overflow | **FAIL** |
| `AREF_1` on non-HeaderI with large index | Traps invalid header or bounds error | Unchecked read from arbitrary memory address | **FAIL** |

---

## 6. Verification Method

To verify the findings:
1. Inspect lines in `crates/xl1200-emu/src/cpu.rs`:
   - `cpu.rs:1137-1145` (`RETURN_MULTIPLE`)
   - `cpu.rs:926-928` (`SETUP_1D_ARRAY`)
   - `cpu.rs:634-641` (`TRUNCATE`/`FLOOR`/`CEILING`/`ROUND`)
2. Compare with OpenGenera ground truth:
   - `linux-vlm/alpha-emulator/ifunfcal.as` lines 118–130 (`DoReturnMultiple`)
   - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~` lines 200–315
   - `.agents/teamwork_preview_spec_miner_macro_inst/report.md` lines 229–236
3. Run test suite:
   ```bash
   nix develop --command cargo test --workspace
   ```
