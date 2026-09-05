# Hard Handoff Report: Challenger 1 Verification of Milestone 1 CPU Pipeline

**Author:** Challenger 1 (`teamwork_preview_challenger_m1_1`)  
**Role:** EMPIRICAL CHALLENGER (critic, specialist)  
**Parent Agent ID:** `50416c9b-bc18-4f33-9caa-f0ad14bfa549`  
**Date:** 2026-09-05  
**Handoff Type:** Hard (Empirical Verdict Rendered)  
**Explicit Verdict:** **`REJECT`**  

---

## 1. Observation

### 1.1 Baseline Test Results (Worker Claims Verified)
1. Full workspace test suite runs cleanly:
   ```bash
   nix develop --command cargo test --workspace
   ```
   Output: 59 passed; 0 failed (36 in `xl1200-emu`, 16 in `e2e_fep_tests`, 5 in `ivory-tape`, 2 in `ivory-disasm`).
2. Cycle stepping on standalone hardware Boot ROM executes 500, 1000, 2000, and 5000 cycles without illegal instructions:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- -s 1000 --no-gui
   ```
   Output: `[*] Batch stepping complete. Final cycle count: 1000`.
3. Strict NIL truthiness is confirmed:
   - `IvoryCpu::is_nil(word)` is `true` exclusively for `DataType::Nil` (`0o24`).
   - For all other 63 data types (including `DataType::Null` `0o00`, `DataType::Fixnum` `0o01` with 0 or non-zero data, `DataType::Symbol` `0o05`, `DataType::Locative` `0o10`), `is_nil` is strictly `false`.
4. Branch pop matrix matches the authentic `ibranchcond` microcode matrix across all 16 conditional branch opcodes (`0o060..=0o077`).

### 1.2 Critical Defect Discovered: Continuation Register Corruption on Nested Calls (Depth >= 2)
In `crates/xl1200-emu/src/cpu.rs`, lines 927–952 (`op::RETURN_SINGLE`) and lines 956–985 (`op::RETURN_MULTIPLE`):
```rust
927: op::RETURN_SINGLE => {
928:     let return_val = self.pop_stack(bus);
929:     if self.state.fp.as_u32() > 0 {
930:         let ret_cont = bus.read_word(self.state.fp);
931:         let control_register = bus.read_word(self.state.fp + 1);
932: 
933:         let caller_frame_size = (self.state.control >> 9) & 0xFF;
934:         let arg_size = control_register.data() & 0xFF;
935: 
936:         let cont_reg = self.registers.read(reg::CONTINUATION).unwrap_or_default();
937:         let return_word = if cont_reg.tag() == DataType::EvenPc || cont_reg.tag() == DataType::OddPc {
938:             cont_reg
939:         } else {
940:             ret_cont
941:         };
942:         let phase = if return_word.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
943:         self.state.pc = Pc::new(Address(return_word.data()), phase);
944:         self.registers.write(reg::CONTINUATION, ret_cont);
...
```
And in lines 914–918 (`FINISH_CALL_*`):
```rust
914: let return_pc = self.state.pc;
915: let ret_tag = if return_pc.phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
916: self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, ret_tag, return_pc.address.as_u32()));
917: bus.write_word(new_fp, Word::new(CdrCode::Jump, ret_tag, return_pc.address.as_u32()));
```

### 1.3 Empirical Proof: Test Failure Output
Empirical test suite `crates/xl1200-emu/tests/m1_adversarial_tests.rs`:
```bash
nix develop --command cargo test --test m1_adversarial_tests test_reproduce_nested_call_depth_2
```
Output:
```text
running 1 test
test test_reproduce_nested_call_depth_2 ... FAILED

failures:

---- test_reproduce_nested_call_depth_2 stdout ----
thread 'test_reproduce_nested_call_depth_2' (350631) panicked at crates/xl1200-emu/tests/m1_adversarial_tests.rs:105:5:
assertion `left == right` failed: Must return to Function A at 0o777400201, but got Address(0o0777401003 / 0x07fe0203)
  left: Address(0o0777401003 / 0x07fe0203)
 right: Address(0o0777400201 / 0x07fe0081)

test result: FAILED. 0 passed; 1 failed; 0 ignored; finished in 0.00s
```

And 10-level deep nested calls:
```bash
nix develop --command cargo test --test m1_adversarial_tests test_adversarial_deep_nested_calls_10_levels
```
Output:
```text
thread 'test_adversarial_deep_nested_calls_10_levels' panicked at crates/xl1200-emu/tests/m1_adversarial_tests.rs:192:9:
assertion `left == right` failed: Caller PC must be restored at depth 9
  left: Address(0o0777421001 / 0x07fe2201)
 right: Address(0o0777420001 / 0x07fe2001)
```

### 1.4 Additional Concurrently Identified Defects
1. **Unconditional Return Push Under `ValueDisposition::Effect`**:
   In `cpu.rs:953`: `self.push_stack(bus, return_val);` runs unconditionally. Under `val_disp == 0` (Effect), the return value must be discarded without advancing `SP`.
   Failing test: `test_challenger2_value_disposition_effect_discards_return_value`.
2. **Hardcoded Argument Count in Function Entry**:
   In `cpu.rs:495`: `let supplied = 0; // Default zero arguments supplied` hardcodes supplied arguments to zero, ignoring caller-supplied arguments in `Control Register`.
   Failing test: `test_challenger2_entry_rest_argument_count_dispatch`.

---

## 2. Logic Chain

1. **Premise 1 (Ivory Call/Return Architecture)**:
   In Ivory and VLM architectures (`docs/function-calling-and-stacks.md` Section 3 & 5, and `linux-vlm/alpha-emulator/fcallmac.lisp` lines 625–670), every stack frame stores the return PC (`Continuation`) at `FP + 0` and the control register at `FP + 1`. When a callee returns, control returns to the caller's PC, and caller stack state is restored from `FP + 0` and `FP + 1`.
2. **Premise 2 (Worker Implementation Bypasses Frame Header on Nested Calls)**:
   In `cpu.rs:936–941`:
   ```rust
   let cont_reg = self.registers.read(reg::CONTINUATION).unwrap_or_default();
   let return_word = if cont_reg.tag() == DataType::EvenPc || cont_reg.tag() == DataType::OddPc {
       cont_reg
   } else {
       ret_cont
   };
   ```
   The CPU unconditionally prioritizes `cont_reg` over `ret_cont` from `self.state.fp`.
3. **Premise 3 (State Stagnation in Register File)**:
   In `FINISH_CALL_*` (line 916), `reg::CONTINUATION` is updated with the callee's return PC.
   When Function C returns to Function B, `RETURN_SINGLE` takes `return_word` from `cont_reg` (Function C's return PC in B) and executes line 944:
   ```rust
   self.registers.write(reg::CONTINUATION, ret_cont);
   ```
   Because `new_fp` was also initialized with Function C's return PC, line 944 writes Function C's return PC back into `reg::CONTINUATION`.
4. **Conclusion of Inference (Failure on Depth >= 2)**:
   When Function B attempts to return to Function A, `cont_reg` still has tag `EvenPc` and holds Function C's return PC. Because `cont_reg` is prioritized over `ret_cont`, Function B returns to Function C's return PC (`0o0777401003`) instead of Function A's return PC (`0o0777400201`). Control flow enters an infinite loop or jumps into wrong code.
5. **Empirical Reproduction**:
   This exact behavior was reproduced by `test_reproduce_nested_call_depth_2` where `cpu.state.pc.address` resumed at `0o0777401003` (Function B) rather than `0o0777400201` (Function A).

---

## 3. Caveats

- Single-level calls (Depth = 1, e.g. Worker M1's `test_two_word_stack_frame_finish_and_return`) pass because only one return occurs before test termination; the stale value in `reg::CONTINUATION` is never read by an outer frame.
- Standalone hardware Boot ROM stepping (`rom.dump`) does not execute nested calls within the first 5,000 cycles, so it did not expose this bug during cycle stepping benchmarks.
- In Coprocessor Mode (MacIvory), `Device-PROM` executes nested driver routines early in its bootstrap, where this bug manifests as premature halting or branching into unmapped data.

---

## 4. Conclusion & Verdict

**Verdict:** **`REJECT`**

Worker Milestone 1 successfully addressed strict NIL truthiness, branch pop count matrix alignment, and caller sequential advancing on `StartCall`. However, the function return pipeline contains a critical defect:
- `RETURN_SINGLE` and `RETURN_MULTIPLE` in `crates/xl1200-emu/src/cpu.rs` cannot unwind nested call stacks (depth >= 2), causing the CPU to loop into the callee rather than returning to the caller.
- `RETURN_SINGLE` unconditionally pushes return values under `ValueDisposition::Effect`, corrupting caller SP.

### Recommended Fix for Worker M1:
1. In `crates/xl1200-emu/src/cpu.rs`, lines 936–944 (`RETURN_SINGLE`) and 969–977 (`RETURN_MULTIPLE`):
   Restore the return PC directly from the stack frame header `ret_cont` (`bus.read_word(self.state.fp)`), rather than prioritizing the stale global register `cont_reg`:
   ```rust
   let phase = if ret_cont.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
   self.state.pc = Pc::new(Address(ret_cont.data()), phase);
   self.registers.write(reg::CONTINUATION, ret_cont);
   ```
2. In lines 953:
   Honor value disposition `val_disp = (self.state.control >> 18) & 0x3`:
   - If `val_disp != 0` (Value or Return), push `return_val` to caller's stack.
   - If `val_disp == 0` (Effect), discard `return_val` without pushing.
3. In line 495 (`ENTRY_REST_*`):
   Compute `supplied` dynamically from `self.state.control & 0xFF` (minus frame header words).

---

## 5. Verification Method

To reproduce the failure and independently verify this report:

1. **Run the reproduction test for 2-level nested call failure**:
   ```bash
   nix develop --command cargo test --test m1_adversarial_tests test_reproduce_nested_call_depth_2
   ```
   Observed failure: Panics at assertion line 105 with `Must return to Function A at 0o777400201, but got Address(0o0777401003)`.

2. **Run the full adversarial test suite**:
   ```bash
   nix develop --command cargo test --test m1_adversarial_tests
   ```
   Observed results: 10 passed; 5 failed (`test_reproduce_nested_call_depth_2`, `test_adversarial_deep_nested_calls_10_levels`, `test_challenger2_nested_return_multiple_continuation_corruption`, `test_challenger2_value_disposition_effect_discards_return_value`, `test_challenger2_entry_rest_argument_count_dispatch`).
