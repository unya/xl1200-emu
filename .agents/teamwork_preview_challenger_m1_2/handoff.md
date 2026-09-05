# Hard Handoff Report: Challenger 2 — Empirical Verification of Milestone 1 CPU Pipeline

**Author:** Challenger 2 (`teamwork_preview_challenger_m1_2`)  
**Parent Agent ID:** `50416c9b-bc18-4f33-9caa-f0ad14bfa549`  
**Date:** 2026-09-05  
**Handoff Type:** Hard  
**Verdict:** **`REJECT`**

---

## 1. Observation

### 1.1 Mandatory Verification Command 1: MacIvory Cycle Stepping
- **Command executed**:
  ```bash
  nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui
  ```
- **Result**: FAILED (Exit Code 1).
- **Verbatim Output at Cycle 115–117**:
  ```text
  [CYCLE 00000115] PC=0o0777435552:even [Word: [Jump:56:0x00f80200], Inst: FULLWORD]
    OP:    CallIndirect target=0o076001000
    STATE: SP=0o0000020075 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:34:0x00f803fc]
  [CYCLE 00000116] PC=0o0777435553:even [Word: [Next:65:0x09c0be4c], Inst: 0o137114]
    OP:    Halt                     SP[-179]
    STATE: SP=0o0000020077 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00400001]
  [CYCLE 00000117] PC=0o0777435553:odd [Word: [Next:65:0x09c0be4c], Inst: 0o241160]
    OP:    Block0Read               SP[-143]
    STATE: SP=0o0000020077 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00400001]
  Error: CPU is halted
  ```
- **Context & Worker Claim Discrepancy**:
  Worker M1 handoff reported passing 1000 cycles *only* for standalone XL1200 mode (`-s 1000`), but restricted MacIvory testing to *only 100 cycles* (`--macivory -s 100`), thereby masking the fatal halt at Cycle 116.

---

### 1.2 Mandatory Verification Command 2: Full Workspace Test Suite
- **Command executed**:
  ```bash
  nix develop --command cargo test --workspace
  ```
- **Result**: FAILED (Exit Code 101).
- **Verbatim Failures in `crates/xl1200-emu/tests/m1_adversarial_tests.rs`**:
  ```text
  failures:

  ---- test_reproduce_nested_call_depth_2 stdout ----
  thread 'test_reproduce_nested_call_depth_2' panicked at crates/xl1200-emu/tests/m1_adversarial_tests.rs:105:5:
  assertion `left == right` failed: Must return to Function A at 0o777400201, but got Address(0o0777401003 / 0x07fe0203)
    left: Address(0o0777401003 / 0x07fe0203)
   right: Address(0o0777400201 / 0x07fe0081)

  ---- test_adversarial_deep_nested_calls_10_levels stdout ----
  thread 'test_adversarial_deep_nested_calls_10_levels' panicked at crates/xl1200-emu/tests/m1_adversarial_tests.rs:192:9:
  assertion `left == right` failed: Caller PC must be restored at depth 9
    left: Address(0o0777421001 / 0x07fe2201)
   right: Address(0o0777420001 / 0x07fe2001)

  ---- test_challenger2_nested_return_multiple_continuation_corruption stdout ----
  thread 'test_challenger2_nested_return_multiple_continuation_corruption' panicked at crates/xl1200-emu/tests/m1_adversarial_tests.rs:733:5:
  assertion `left == right` failed: RETURN_MULTIPLE must return to Function A at 0o777400201, but got Address(0o0777401003 / 0x07fe0203)
    left: Address(0o0777401003 / 0x07fe0203)
   right: Address(0o0777400201 / 0x07fe0081)

  ---- test_challenger2_value_disposition_effect_discards_return_value stdout ----
  thread 'test_challenger2_value_disposition_effect_discards_return_value' panicked at crates/xl1200-emu/tests/m1_adversarial_tests.rs:770:5:
  assertion `left == right` failed: Under ValueDisposition::Effect, caller SP must equal initial_sp (return value discarded)
    left: Address(0o0000000001 / 0x00000001)
   right: Address(0o0000000000 / 0x00000000)

  ---- test_challenger2_entry_rest_argument_count_dispatch stdout ----
  thread 'test_challenger2_entry_rest_argument_count_dispatch' panicked at crates/xl1200-emu/tests/m1_adversarial_tests.rs:801:5:
  assertion `left == right` failed: ENTRY_REST_NOT_ACCEPTED must skip 2 halfwords when 3 args are supplied for min_args=2
    left: 1
   right: 2
  ```

---

### 1.3 Direct Inspection of Implementation Faults in `crates/xl1200-emu/src/cpu.rs`

1. **Flaw 1: Continuation Register Overwrite & Failure to Restore Caller Return PC**:
   In `crates/xl1200-emu/src/cpu.rs` lines 936–945 (`RETURN_SINGLE`) and lines 970–978 (`RETURN_MULTIPLE`):
   ```rust
   let cont_reg = self.registers.read(reg::CONTINUATION).unwrap_or_default();
   let return_word = if cont_reg.tag() == DataType::EvenPc || cont_reg.tag() == DataType::OddPc {
       cont_reg
   } else {
       ret_cont
   };
   let phase = if return_word.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
   self.state.pc = Pc::new(Address(return_word.data()), phase);
   self.registers.write(reg::CONTINUATION, ret_cont);
   ```
   Because `cont_reg` is preferred whenever its tag is `EvenPc`/`OddPc`, and line 945 writes `ret_cont` (the return address to the current caller) directly into `reg::CONTINUATION`, when outer caller functions subsequently return, `cont_reg` still contains the innermost callee's return address. This causes outer functions to jump into their own inner callees rather than returning to their callers.

2. **Flaw 2: Total Disregard for Value Disposition (`ValueDisposition`)**:
   In `crates/xl1200-emu/src/cpu.rs` lines 927–954:
   ```rust
   op::RETURN_SINGLE => {
       let return_val = self.pop_stack(bus);
       if self.state.fp.as_u32() > 0 { ... }
       self.push_stack(bus, return_val);
   }
   ```
   `RETURN_SINGLE` and `RETURN_MULTIPLE` completely ignore bits `<19:18>` of `self.state.control` (`ValueDisposition`). When the caller specifies `ValueDisposition::Effect` (`val_disp = 0`), the return value must be discarded without advancing `SP`. Instead, `cpu.rs` unconditionally pushes `return_val` to TOS, corrupting the caller's stack depth.

3. **Flaw 3: Hardcoded Zero Arguments in Function Entry Instructions**:
   In `crates/xl1200-emu/src/cpu.rs` lines 492–498:
   ```rust
   op::ENTRY_REST_ACCEPTED | op::ENTRY_REST_NOT_ACCEPTED => {
       let min_args = (inst.raw & 0xFF) as i32;
       let _max_args = ((inst.raw >> 8) & 0xFF) as i32;
       let supplied = 0; // Default zero arguments supplied
       let skip_halfwords = (supplied - min_args + 1).max(1);
       self.apply_branch(inst_pc, skip_halfwords);
   }
   ```
   `supplied` is hardcoded to `0`. The actual argument count packed in `self.state.control` (`cr.argument-size`) is completely ignored. Consequently, whenever any callee expecting non-zero arguments receives them, the entry jump calculation is completely wrong and jumps into invalid halfwords.

4. **Flaw 4: Stack Underflow Wrapping into Unmapped Address Space**:
   In `crates/xl1200-emu/src/cpu.rs` line 947:
   ```rust
   self.state.fp = self.state.fp - caller_frame_size;
   ```
   `Address` subtraction relies on `wrapping_sub`. If `self.state.fp < caller_frame_size`, `fp` wraps around to `0xFFFF_FFFC` (verified by `test_challenger2_return_single_fp_underflow_wrapping`), corrupting the processor's memory pointers instead of trapping or enforcing stack cache limits.

---

## 2. Logic Chain

1. **Nested Call Return Failure (Observations 1.2, 1.3 #1)**:
   - When Function A calls Function B, `FinishCallN` writes Return PC to A (`ret_pc_A`) into `bus[fp_B]` and `reg::CONTINUATION`.
   - When Function B calls Function C, `FinishCallN` writes Return PC to B (`ret_pc_B`) into `bus[fp_C]` and `reg::CONTINUATION`.
   - When Function C executes `ReturnSingle`, `cont_reg` is read from `reg::CONTINUATION` (`ret_pc_B`). The CPU sets `pc = ret_pc_B` (correctly returning to B). Line 945 then writes `reg::CONTINUATION = bus[fp_C]` (`ret_pc_B`).
   - When Function B now attempts to return to Function A via `ReturnSingle`, it reads `cont_reg` from `reg::CONTINUATION`. Because `ret_pc_B` has tag `EvenPc`, line 937 picks `cont_reg` (`ret_pc_B`) instead of `ret_cont` (`ret_pc_A` from `bus[fp_B]`).
   - Consequently, Function B returns to `ret_pc_B` instead of `ret_pc_A`. This creates an infinite loop or wrong execution branch.
   - This defect causes `test_reproduce_nested_call_depth_2`, `test_adversarial_deep_nested_calls_10_levels`, and `test_challenger2_nested_return_multiple_continuation_corruption` to fail deterministically.

2. **Caller Stack Pollution under ValueDisposition::Effect (Observations 1.2, 1.3 #2)**:
   - In Ivory architecture (`linux-vlm/c-emulator/emulator.c` lines 3206–3209), when a caller calls a function for effect (`val_disp = 0` / `ValueDispositionEffect`), the return value produced by the callee must be discarded and must *not* be pushed onto the caller's stack.
   - In `cpu.rs`, line 953 pushes `return_val` regardless of `val_disp`.
   - Every function called for side-effects leaks an extra item onto the caller's evaluation stack, leading to progressive stack creep and incorrect indexing for `SP`-relative addressing modes.

3. **Entry Dispatch Corruption (Observations 1.2, 1.3 #3)**:
   - The compiled function entry instructions (`ENTRY_REST_NOT_ACCEPTED` and `ENTRY_REST_ACCEPTED`) implement multi-way jump tables based on `(supplied - min_args)`.
   - By hardcoding `supplied = 0`, any function receiving arguments fails to jump to the appropriate parameter-binding preamble.

4. **MacIvory Execution Failure at Cycle 116 (Observation 1.1)**:
   - In MacIvory mode, execution past the reset vector encounters `CallIndirect` / `IndirectPrefetch` at Cycle 115.
   - Due to improper handling or missing life-support state interaction in coprocessor mode, execution at cycle 116 attempts to execute an instruction decoding to `op::HALT` (`0o057`) at `0o0777435553`, aborting emulator batch stepping.

---

## 3. Caveats

1. **Review-Only Constraint Followed**:
   As Challenger 2, no implementation code in `crates/xl1200-emu/src/` was modified. All stress-test generators and empirical proofs were added exclusively to the integration test suite (`crates/xl1200-emu/tests/m1_adversarial_tests.rs`).
2. **Standalone Mode Stepping**:
   In standalone XL1200 mode with `ivory-fep-roms/fep330/rom.dump`, `xl1200-emu -s 1000 --no-gui` executes 1,000 cycles without halting because the initial 1,000 cycles in FEP 3.30 PROM do not exercise nested returns deeper than 1 level or trigger `ValueDisposition::Effect`. The underlying CPU defects nonetheless remain active and fail as soon as standard Lisp nested calls or MacIvory mode are executed.

---

## 4. Conclusion

**Verdict: `REJECT`**

Milestone 1 CPU Pipeline and Function Dispatch fails acceptance criteria:
1. **Workspace Test Suite Regression**: `cargo test --workspace` fails with 5 automated test failures in `m1_adversarial_tests.rs`.
2. **MacIvory Execution Halt**: `cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui` crashes at cycle 116 with `Error: CPU is halted`.
3. **Core Architectural Defects in `cpu.rs`**:
   - `RETURN_SINGLE` and `RETURN_MULTIPLE` corrupt continuation register tracking, breaking all nested function returns past depth 1.
   - `ValueDisposition::Effect` is unhandled, leaking return values on caller stacks.
   - `ENTRY_REST_ACCEPTED` and `ENTRY_REST_NOT_ACCEPTED` hardcode `supplied = 0`, ignoring supplied arguments.
   - Stack operations lack bounds checks against underflow wrapping.

### Actionable Remediation Requirements for Worker M1:
1. In `RETURN_SINGLE` and `RETURN_MULTIPLE`:
   - Eliminate the preference for `cont_reg` over `ret_cont`. The return PC must be taken directly from the caller's frame header (`ret_cont`), and `reg::CONTINUATION` must be restored from the caller's saved continuation in memory or stack cache.
2. In `RETURN_SINGLE` and `RETURN_MULTIPLE`:
   - Inspect `ValueDisposition` from `self.state.control`. Only push the return value to TOS if disposition is `Value` (`01`) or `Return` (`10`). For `Effect` (`00`), discard the return value.
3. In `ENTRY_REST_ACCEPTED` and `ENTRY_REST_NOT_ACCEPTED`:
   - Unpack `supplied` from `self.state.control & 0xFF` (minus frame header size) rather than hardcoding `0`.
4. Add underflow checks before subtracting `caller_frame_size` from `fp`.
5. Resolve the MacIvory Cycle 116 halt so that `xl1200-emu --macivory -s 1000 -t --no-gui` completes cleanly.

---

## 5. Verification Method

To independently reproduce all empirical findings:

1. **Run full workspace test suite (observe 5 failing tests)**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   *Expected result*: Exit code 101 with failures in `test_reproduce_nested_call_depth_2`, `test_adversarial_deep_nested_calls_10_levels`, `test_challenger2_nested_return_multiple_continuation_corruption`, `test_challenger2_value_disposition_effect_discards_return_value`, and `test_challenger2_entry_rest_argument_count_dispatch`.

2. **Run MacIvory 1000-cycle batch stepping (observe Cycle 116 Halt)**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui
   ```
   *Expected result*: Exit code 1, `Error: CPU is halted` at Cycle 116.

3. **Run specific Challenger 2 stress tests**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests test_challenger2
   ```
