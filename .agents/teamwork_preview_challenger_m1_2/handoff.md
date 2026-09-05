# Empirical Challenge & Review Handoff Report: Milestone 1 Macroinstructions

**Agent**: `teamwork_preview_challenger_m1_2` (Empirical Challenger: critic, specialist)  
**Date**: 2026-09-05  
**Target Milestone**: Milestone 1: Extended Ivory Macroinstruction Set  
**Parent Conversation ID**: `21e1df90-4b98-4fb9-8a47-3eed6d1f3a73`  
**Verdict**: **REJECT**

---

## 1. Observation

Adversarial stress-testing was executed against the Milestone 1 macroinstruction implementation in `crates/xl1200-emu/src/cpu.rs` and `crates/ivory-core/src/instruction.rs` via an independent empirical test harness created at `crates/xl1200-emu/tests/m1_macro_inst_challenger_tests.rs`.

Test execution command:
```bash
nix develop --command cargo test -p xl1200-emu --test m1_macro_inst_challenger_tests
```

### 1.1 Test Suite Results
Out of 13 adversarial tests:
- **9 passed**:
  - `test_adversarial_aref1_boundary_conditions`
  - `test_adversarial_aset1_boundary_conditions`
  - `test_adversarial_array_leader_boundary_conditions`
  - `test_adversarial_element_types`
  - `test_adversarial_aloc1_rejection_rules`
  - `test_adversarial_bit_packed_mutation_isolation`
  - `test_adversarial_nested_calls_and_returns_stack_balance`
  - `test_adversarial_return_multiple_disposition_effect`
  - `test_adversarial_return_multiple_disposition_value_count0_and_count1`
- **4 failed with reproducible panics**:
  - `test_adversarial_return_multiple_disposition_value_prune_multiple`
  - `test_adversarial_return_multiple_disposition_multiple_pushes_count`
  - `test_adversarial_setup_1d_array_type_safety`
  - `test_adversarial_aset1_boolean_truth_values`

### 1.2 Verbatim Observations & Failure Outputs

#### Observation 1: `ReturnMultiple` Value Disposition Value Stack Leakage
In `crates/xl1200-emu/src/cpu.rs` lines 1137–1145:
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
When caller expects a single value (`val_disp == 1`), if callee returns $N > 1$ values (e.g. $N = 3$), all $N$ values are pushed to caller's stack.
Verbatim test failure from `test_adversarial_return_multiple_disposition_value_prune_multiple`:
```text
thread 'test_adversarial_return_multiple_disposition_value_prune_multiple' panicked at crates/xl1200-emu/tests/m1_macro_inst_challenger_tests.rs:478:5:
assertion `left == right` failed: Value disposition with count 3 MUST push exactly 1 value (V0), pruning remaining values to prevent stack leak
  left: Address(0o0000000003 / 0x00000003)
 right: Address(0o0000000001 / 0x00000001)
```

#### Observation 2: `ReturnMultiple` Value Disposition Multiple Missing Count
In `crates/xl1200-emu/src/cpu.rs` lines 1137–1145:
When caller expects multiple values (`val_disp == 3`), `cpu.rs` only loops over `vals`, never pushing `Fixnum N` to the top of the caller stack.
Verbatim test failure from `test_adversarial_return_multiple_disposition_multiple_pushes_count`:
```text
thread 'test_adversarial_return_multiple_disposition_multiple_pushes_count' panicked at crates/xl1200-emu/tests/m1_macro_inst_challenger_tests.rs:506:9:
assertion `left == right` failed: Multiple disposition with count 0 must push Fixnum 0 on caller stack (SP = init + 1)
  left: Address(0o0000000000 / 0x00000000)
 right: Address(0o0000000001 / 0x00000001)
```

#### Observation 3: `Setup1DArray` Non-Array Type Bypass
In `crates/xl1200-emu/src/cpu.rs` lines 924–928:
```rust
op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
    let arr_ptr = self.read_operand(inst, bus);
    if arr_ptr.tag() == DataType::List {
        return Err(format!("SETUP_1D_ARRAY operand not an array: got {:?}", arr_ptr.tag()));
    }
```
The check only rejects `DataType::List`. Any other data type (`Fixnum`, `Symbol`, `Character`, `Nil`) bypasses the guard and is dereferenced as memory address.
Verbatim test failure from `test_adversarial_setup_1d_array_type_safety`:
```text
thread 'test_adversarial_setup_1d_array_type_safety' panicked at crates/xl1200-emu/tests/m1_macro_inst_challenger_tests.rs:364:5:
SETUP_1D_ARRAY must reject Fixnum operand
```

#### Observation 4: `Aset1` Boolean Array Mutation Clobbering / Loss of Truthiness
In `crates/xl1200-emu/src/cpu.rs` lines 1281–1288:
```rust
let word_index = index >> packing;
let elem_size = 32 >> packing;
let shift = (index & ((1 << packing) - 1)) * elem_size;
let mask = (1u32 << elem_size) - 1;
let addr = Address(array_word.data() + 1 + word_index);
let old_word = bus.read_word(addr);
let updated = (old_word.data() & !(mask << shift)) | ((new_val.data() & mask) << shift);
```
For 1-bit boolean arrays (`packing == 5`, `elem_size == 1`, `mask == 1`), `new_val.data() & 1` is used directly. When passing a non-NIL Symbol `T` (e.g. at memory address `0x2000`, an even address), bit 0 is `0`. The instruction deposits `0` (false) into the boolean array. Subsequent `AREF_1` returns `DataType::Nil`.
Verbatim test failure from `test_adversarial_aset1_boolean_truth_values`:
```text
thread 'test_adversarial_aset1_boolean_truth_values' panicked at crates/xl1200-emu/tests/m1_macro_inst_challenger_tests.rs:293:5:
assertion `left != right` failed: Storing non-nil Symbol T must set boolean bit to true (not NIL)
  left: Nil
 right: Nil
```

---

## 2. Logic Chain

1. **Per OpenGenera & VLM Specification**:
   - In `linux-vlm/alpha-emulator/ifunfcal.as` lines 118–150 and `report.md` Section 3.3:
     - When caller expects a single value (`ValueDispositionValue`), `(stack-read arg3 arg3)` fetches only the first value $V_0$ (or `NIL` if $N = 0$). Any additional values $V_1 \dots V_{N-1}$ are discarded so the caller receives exactly 1 value.
     - When caller expects multiple values (`ValueDispositionMultiple`), line 130 executes `(stack-push-fixnum arg1 t1 "push the MV return count")`, placing `Fixnum N` on top of the returned values on the caller stack.
2. **From Observation 1**:
   - `cpu.rs` pushes all $N$ values when `val_disp == 1` and `count > 1`.
   - Inference: In `(let ((x (multi-val-fn))) ...)`, caller's stack pointer leaks by $N - 1$ words, throwing off all subsequent stack offsets.
3. **From Observation 2**:
   - `cpu.rs` fails to push `Fixnum N` when `val_disp == 3`.
   - Inference: Breaks `multiple-value-bind` and `TakeValues` (0o106), which expects to pop the Fixnum count from TOS.
4. **From Observation 3**:
   - `linux-vlm/alpha-emulator/imacarra.lisp` line 591 specifies `(CheckAdjacentDataTypes atag TypeArray 2 ...)` which only accepts `TypeArray` and `TypeString`, trapping with `setup-array-operand-not-array` otherwise.
   - `cpu.rs` only rejects `DataType::List`, allowing `Fixnum`, `Symbol`, `Character`, `Nil` to masquerade as arrays.
5. **From Observation 4**:
   - `linux-vlm/alpha-emulator/imacarra.lisp` lines 467–472 explicitly converts boolean elements:
     ```lisp
     (|ArrayElementTypeBoolean|
       (BIS zero 1 ,vdata)
       (SUBQ ,temp |TypeNIL| ,temp)
       (BNE ,temp ,shovebits "J. if True")
       (BIS zero zero ,vdata)
       (BR zero ,shovebits "J. if False"))
     ```
   - In Lisp, any non-NIL value is true. `cpu.rs` evaluated `new_val.data() & 1` directly without checking `DataType::Nil`, transforming Symbol `T` into `0` (`NIL`).
6. **Conclusion**: The implementation violates the authoritative Ivory instruction specification and value disposition contracts. The implementation cannot be approved in this state.

---

## 3. Caveats

- 1D array boundary conditions (`index == length`, `index < 0`, `leader_length` bounds), locative generation (`Aloc1` / `AlocLeader`), bit-packed mutation isolation without neighbour clobbering, and nested call/return frame balances were verified and proven robust.
- The failure is isolated strictly to the 4 bugs identified above.

---

## 4. Conclusion & Required Remediations

**Verdict**: **REJECT**

The worker must address the following 4 issues in `crates/xl1200-emu/src/cpu.rs`:

1. **Fix `ReturnMultiple` Value Disposition (`val_disp == 1`)**:
   - If `val_disp == 1`:
     - If `count == 0`: push `Word::new(CdrCode::Next, DataType::Nil, 0)`.
     - If `count >= 1`: push only `vals.last()` (which is $V_0$), discarding excess return values.
2. **Fix `ReturnMultiple` Multiple Disposition (`val_disp == 3`)**:
   - If `val_disp == 3`:
     - Push all $N$ values `for v in vals.into_iter().rev() { self.push_stack(bus, v); }`.
     - Push `Word::new(CdrCode::Next, DataType::Fixnum, count as u32)`.
3. **Fix `Setup1DArray` Operand Validation**:
   - Replace `if arr_ptr.tag() == DataType::List` with:
     ```rust
     if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String && arr_ptr.tag() != DataType::Locative {
         return Err(format!("SETUP_1D_ARRAY operand not an array: got {:?}", arr_ptr.tag()));
     }
     ```
4. **Fix `Aset1` Boolean Element Truthiness**:
   - When `header.tag() == DataType::HeaderI`:
     - Extract `elem_type = (header.data() >> 30) & 0x3;`
     - If `elem_type == 2` (Boolean):
       - If `new_val.tag() == DataType::Nil` (or `new_val == NIL`): bit value is `0`.
       - Else: bit value is `1`.
     - Use that bit value when inserting into packed word.

---

## 5. Verification Method

To independently verify the bugs and subsequent fixes:

1. **Run the challenger test suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m1_macro_inst_challenger_tests
   ```
   *Pass criteria*: All 13 tests pass (currently 4 fail as documented above).

2. **Run the worker's original test suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test macroinstruction_tests
   ```
   *Note*: The worker will need to update `macroinstruction_tests.rs` line 415 to assert `initial_sp + 4` and check for the TOS `Fixnum 3` count in `test_return_multiple_disposition_matrix`.

3. **Run the complete workspace test suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
