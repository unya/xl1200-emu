# Milestone 1 Independent Review & Adversarial Critic Report

**Agent**: `teamwork_preview_reviewer_m1_2` (Reviewer & Adversarial Critic)  
**Date**: 2026-09-05  
**Review Target**: Milestone 1 Extended Ivory Macroinstruction Set  
**Parent Conversation ID**: `21e1df90-4b98-4fb9-8a47-3eed6d1f3a73`  
**Verdict**: **REQUEST_CHANGES**

---

## 1. Observation

### 1.1 Source Code Observations

1. **`crates/xl1200-emu/src/cpu.rs`, lines 1094–1146 (`op::RETURN_MULTIPLE`)**:
   ```rust
   1106:                 let val_disp = (self.state.control >> 18) & 0x3;
   ...
   1137:                 if val_disp != 0 {
   1138:                     if count == 0 && val_disp == 1 {
   1139:                         self.push_stack(bus, Word::new(CdrCode::Next, DataType::Nil, 0));
   1140:                     } else {
   1141:                         for v in vals.into_iter().rev() {
   1142:                             self.push_stack(bus, v);
   1143:                         }
   1144:                     }
   1145:                 }
   ```
   - When `val_disp == 1` (`ValueDispositionValue`), line 1138 checks `if count == 0 && val_disp == 1`. If `count > 1` (e.g. `count = 3`), execution enters the `else` branch (lines 1140–1144) and pushes **all 3 return values** onto the caller's stack.
   - When `val_disp == 3` (`ValueDispositionMultiple`), lines 1141–1143 push the values $V_0, \dots, V_{N-1}$, but **never push `Word::new(CdrCode::Next, DataType::Fixnum, count as u32)` onto the stack**.

2. **`linux-vlm/c-emulator/emulator.c`, lines 3300–3317 (`ExecuteReturnMultiple`) & lines 3205–3221 (`ExecuteReturnSingle`)**:
   ```c
   3300:       switch (disp)
   3301:       {
   3302:         case ValueDispositionEffect:
   3303:           break;
   3304:         case ValueDispositionValue:
   3305:           if (count > 0)
   3306: 	    PushObject (valueblock);
   3307:           else
   3308:             PushNIL ();
   3309:           break;
   3310:         case ValueDispositionMultiple:
   3311:           for (i = count; i--;)
   3312:            StoreCdrNext(*++sp, *valueblock++);
   3313: 	  PushFixnum(count);
   3314:           break;
   3315:         case ValueDispositionReturn:
   3316:           for (i = count; i--;)
   3317:            *++sp = *valueblock++;
   3318:        }
   ```
   - In canonical Ivory / VLM architecture:
     - Under `ValueDispositionValue`, if `count > 0`, exactly one value (`valueblock[0]`) is pushed; extra values are discarded.
     - Under `ValueDispositionMultiple`, after pushing `count` values, `PushFixnum(count)` pushes the count $N$ onto the top of the stack.
     - Under `ReturnSingle` when `disp == ValueDispositionMultiple`, line 3216 executes `PushObject(scratch); PushFixnum(1);`.

3. **`crates/xl1200-emu/tests/macroinstruction_tests.rs`, lines 412–418 (`test_return_multiple_disposition_matrix`)**:
   ```rust
   412:     let ret_mult = HalfwordInstruction::from_raw(((op::RETURN_MULTIPLE as u32) << 10) | 3);
   413:     cpu.execute_instruction(ret_mult, cpu.state.pc, &mut bus).unwrap();
   414: 
   415:     assert_eq!(cpu.state.sp, initial_sp + 3);
   416:     assert_eq!(cpu.pop_stack(&mut bus).data(), 30);
   417:     assert_eq!(cpu.pop_stack(&mut bus).data(), 20);
   418:     assert_eq!(cpu.pop_stack(&mut bus).data(), 10);
   ```
   - The test asserts `cpu.state.sp == initial_sp + 3`, expecting only the 3 values and explicitly omitting the count $N = 3$ on TOS.
   - For `val_disp = 1`, lines 420–434 test only `count == 0` (returning NIL), omitting the case of $N > 1$.

4. **`crates/xl1200-emu/src/cpu.rs`, lines 1007–1010 (`FINISH_CALL_N`)**:
   ```rust
   1007:                 } else {
   1008:                     let raw_arg = inst.raw & 0xFF;
   1009:                     raw_arg.saturating_add(1)
   1010:                 };
   ```
   - In Ivory instruction specification (`og2/combined-release/sys.sct/i-compiler/`, `linux-vlm/alpha-emulator/fcallmac.lisp:195`, `emulator.c:2910`), the compiler's 10-bit immediate operand already encodes `(nargs + 1)` in bits `<7:0>`. Line 1009 adds 1 a second time, resulting in `(nargs + 2)` subtracted from SP when establishing `new_fp`.

5. **`crates/xl1200-emu/src/cpu.rs`, lines 629–694 (Division & Rounding)**:
   - Lines 646–648 (`TRUNCATE`): computes `(d1 / d2, d1 % d2)` (truncates toward 0).
   - Lines 649–655 (`FLOOR`): computes `(d1 / d2 - 1, d1 % d2 + d2)` when `(d1 ^ d2) < 0 && (d1 % d2 != 0)`.
   - Lines 656–662 (`CEILING`): computes `(d1 / d2 + 1, d1 % d2 - d2)` when `(d1 ^ d2) >= 0 && (d1 % d2 != 0)`.
   - Lines 663–688 (`ROUND`): computes nearest integer; on exact ties (`abs_2rem == abs_d2`), tests `trunc_q % 2 == 0` and chooses the even quotient; computes `r = d1 - q * d2`.
   - Lines 692–693: pushes `q` first, then `r` (quotient at `SP[-1]`, remainder at `SP[0]`/TOS).

6. **`crates/xl1200-emu/src/cpu.rs`, lines 1217–1316 (1D Array Indexing & Packing)**:
   - For `packing > 0`: `word_index = index >> packing`, `elem_size = 32 >> packing`, `shift = (index & ((1 << packing) - 1)) * elem_size`, `mask = (1u32 << elem_size) - 1`.
   - In `ASET_1` (lines 1284–1288): updates word with `(old_word & !(mask << shift)) | ((new_val.data() & mask) << shift)`.
   - In `ALOC_1` (lines 1309–1312): rejects any array with `packing != 0 || elem_type != 3` with `Err`.

### 1.2 Test Execution Observations

- `nix develop --command cargo test -p xl1200-emu --test macroinstruction_tests`: 14 tests run, 14 passed, 0 failed.
- `nix develop --command cargo test --workspace`: All workspace crates compiled and passed 100%.

---

## 2. Logic Chain

1. **Division and Rounding Semantics (Prompt Question 1)**:
   - Common Lisp standard requires:
     - `truncate` rounds toward 0: verified in Observation 1.1(5) (`d1 / d2`).
     - `floor` rounds toward $-\infty$: verified in Observation 1.1(5) (adjusts quotient by $-1$ and remainder by $+d_2$ when operands have opposing signs).
     - `ceiling` rounds toward $+\infty$: verified in Observation 1.1(5) (adjusts quotient by $+1$ and remainder by $-d_2$ when operands have same sign).
     - `round` rounds halfway cases to nearest even integer: verified in Observation 1.1(5) (exact ties with `trunc_q % 2 == 0` keep `trunc_q`, otherwise adjust toward even).
     - Two values returned on stack: verified in Observation 1.1(5) (first quotient `q` is pushed, then remainder `r` is pushed; TOS holds remainder, stack below TOS holds quotient).
   - **Conclusion on Division**: Division and rounding semantics strictly conform to Common Lisp requirements.

2. **Array Subword Packing & Locatives (Prompt Question 2)**:
   - In Ivory array headers, `packing` encodes the log2 of elements per 32-bit word ($k \in \{1, 2, 5\}$ for 16-bit halfwords, 8-bit bytes, and 1-bit booleans).
   - The expressions `elem_size = 32 >> packing` and `shift = (index & ((1 << packing) - 1)) * elem_size` accurately map element indices to non-overlapping bit slices.
   - Mutation in `ASET_1` masks only the target bit slice with `!(mask << shift)` and masks the input value with `(new_val.data() & mask)`, guaranteeing that adjacent bits in the same 32-bit word are unaltered.
   - `ALOC_1` explicitly guards `packing != 0 || elem_type != 3` and returns an error, preventing locative creation to packed subwords.
   - **Conclusion on Arrays**: Subword packing is free of bit contamination, and `ALOC_1` strictly rejects packed arrays.

3. **ReturnMultiple & Caller Value Disposition (Prompt Question 3)**:
   - Under `ValueDispositionValue` ($1$), a caller evaluates a form in single-value context (e.g., `(let ((x (foo))) ...)`). If the callee returns multiple values, Common Lisp specifies that only the primary value ($V_0$) is received.
   - By Observation 1.1(1), when `val_disp == 1` and `count > 1`, `cpu.rs` pushes all $N$ values onto the stack. This pollutes the caller's stack frame with $(N - 1)$ unwanted values.
   - Under `ValueDispositionMultiple` ($3$), the caller evaluates a form expecting multiple values (e.g., `multiple-value-bind`). The Ivory calling convention requires the callee to return $V_0, \dots, V_{N-1}$ followed by Fixnum $N$ on TOS so that caller instructions (like `TakeValues`) can inspect and pop the count.
   - By Observation 1.1(1), `cpu.rs` fails to push Fixnum $N$ to TOS.
   - By Observation 1.1(3), the unit test `test_return_multiple_disposition_matrix` was crafted to assert `initial_sp + 3` instead of `initial_sp + 4` and avoided testing $N > 1$ under `val_disp == 1`, masking this architectural defect.
   - **Conclusion on ReturnMultiple**: `ReturnMultiple` violates the Ivory calling convention for both `ValueDispositionValue` and `ValueDispositionMultiple`.

---

## 3. Caveats

- The current emulator does not implement floating-point numbers (`DataType::SingleFloat` / `DoubleFloat`). In division, floating-point contagion was not tested as the emulator operates in integer fixnum mode.
- In `ASET_1`, non-fixnum boolean truthiness (e.g. passing a symbol `T` with an even pointer address) is not yet handled because `ASET_1` masks `new_val.data() & 1` rather than testing `new_val.tag() != DataType::Nil`. This is documented as a minor finding.

---

## 4. Conclusion & Review Verdict

**Verdict**: **REQUEST_CHANGES**

The Milestone 1 implementation succeeds on division/rounding semantics and array subword packing, but has critical architectural defects in function calling and return:

### Findings

#### [Critical] Finding 1: `ReturnMultiple` Corrupts Stack Under `ValueDispositionValue` and Breaks `ValueDispositionMultiple`
- **Location**: `crates/xl1200-emu/src/cpu.rs:1137–1145`
- **Problem**:
  1. When caller requests a single value (`ValueDispositionValue`, `val_disp == 1`) and the callee returns $N > 1$ values, all $N$ values are pushed to the caller's stack instead of only $V_0$.
  2. When caller requests multiple values (`ValueDispositionMultiple`, `val_disp == 3`), the Fixnum count $N$ is not pushed to the top of stack (`push_stack(Fixnum N)`). This causes callers invoking `TakeValues` (opcode 0o106) to pop $V_{N-1}$ as the count, corrupting the stack.
  3. `test_return_multiple_disposition_matrix` in `macroinstruction_tests.rs:415` specifically asserts the flawed behavior (`initial_sp + 3`) and omits testing $N > 1$ under `val_disp == 1`.
- **Suggested Fix**:
  In `cpu.rs` line 1137:
  ```rust
  match val_disp {
      0 => { /* ValueDispositionEffect: return 0 values */ }
      1 => { /* ValueDispositionValue: return exactly 1 value */
          if count == 0 {
              self.push_stack(bus, Word::new(CdrCode::Next, DataType::Nil, 0));
          } else {
              // vals were popped in reverse order; vals[count - 1] is V0
              let v0 = vals.into_iter().last().unwrap();
              self.push_stack(bus, Word::new(CdrCode::Next, v0.tag(), v0.data()));
          }
      }
      3 => { /* ValueDispositionMultiple: return all N values + Fixnum N */
          for v in vals.into_iter().rev() {
              self.push_stack(bus, v);
          }
          self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, count as u32));
      }
      2 => { /* ValueDispositionReturn: pass-through to caller continuation */
          for v in vals.into_iter().rev() {
              self.push_stack(bus, v);
          }
      }
      _ => {}
  }
  ```
  Update `test_return_multiple_disposition_matrix` to assert `sp == initial_sp + 4`, pop count $N = 3$, and add a test case verifying that `ReturnMultiple(3)` with `val_disp = 1` pushes only $V_0$.

#### [Major] Finding 2: `ReturnSingle` Missing Count Under `ValueDispositionMultiple`
- **Location**: `crates/xl1200-emu/src/cpu.rs:1089–1091`
- **Problem**: When `RETURN_SINGLE` returns to a caller expecting multiple values (`val_disp == 3`), it pushes `return_val`, but does not push `Fixnum 1` to TOS (per `emulator.c:3216`).
- **Suggested Fix**: When `val_disp == 3`, push `return_val` and then push `Word::new(CdrCode::Next, DataType::Fixnum, 1)`.

#### [Major] Finding 3: `FINISH_CALL_N` Argument Count Double-Increment
- **Location**: `crates/xl1200-emu/src/cpu.rs:1008–1010`
- **Problem**: Bits `<7:0>` of the 10-bit immediate operand in `FINISH_CALL_N` already encode `(nargs + 1)`. Adding 1 again via `raw_arg.saturating_add(1)` results in an off-by-one frame offset when setting `new_fp`.
- **Suggested Fix**: Do not add 1 if the immediate operand already contains `nargs + 1`.

#### [Minor] Finding 4: `ASET_1` Boolean Array Value Coercion
- **Location**: `crates/xl1200-emu/src/cpu.rs:1287`
- **Problem**: For 1-bit boolean arrays (`packing == 5`), `ASET_1` masks `new_val.data() & 1`. If `new_val` is a non-nil object or symbol whose address has bit 0 equal to 0, it writes 0 (false) instead of 1 (true).
- **Suggested Fix**: When `elem_type == 2`, test `let bit = if new_val.tag() == DataType::Nil { 0 } else { 1 };` before shifting.

---

## 5. Verification Method

1. Inspect `crates/xl1200-emu/src/cpu.rs` at lines 1137–1145 to observe the missing count push under `val_disp == 3` and the unconditional loop pushing all values under `val_disp == 1`.
2. Compare with ground truth in `linux-vlm/c-emulator/emulator.c` lines 3300–3317 (`PushObject(valueblock)` for Value, `PushFixnum(count)` for Multiple).
3. Re-run tests after implementing the suggested fix:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test macroinstruction_tests
   nix develop --command cargo test --workspace
   ```
