# Hard Handoff Report: Milestone 1 CPU Pipeline & Function Dispatch Delivery

**Author:** Worker Milestone 1 CPU (`teamwork_preview_worker_m1_1`)  
**Parent Agent ID:** `50416c9b-bc18-4f33-9caa-f0ad14bfa549`  
**Date:** 2026-09-05  
**Handoff Type:** Hard (Task Complete)  

---

## 1. Observation

1. **Assigned File Scope & Ownership**:
   - Exclusively modified: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs`.
   - Zero changes made outside this file.

2. **Milestone 1 Implementation Fixes**:
   - **Strict NIL Truthiness**:
     In `crates/xl1200-emu/src/cpu.rs` (lines 121–125):
     ```rust
     pub fn is_nil(word: Word) -> bool {
         word.tag() == DataType::Nil
     }
     ```
     `DataType::Null` (`0o00`) and uninitialized words do NOT evaluate as boolean false.
   - **Fullword Call Sequential Execution (`START-CALL`)**:
     In `crates/xl1200-emu/src/cpu.rs` (lines 255–293):
     For `CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`, and prefetch variants (`0o50..=0o57`), the CPU pushes an authentic 2-word stack frame header, records the callee target in `reg::CONTINUATION`, and advances sequentially in the caller (`PC = current_pc.address + 1, Phase::Even`), never branching immediately on `CdrCode::Jump`.
   - **Authentic 2-Word Stack Frame Header & Dynamic Restoration**:
     - Frame header consists of exactly 2 words: `FP+0`: Continuation (`ret_pc`), `FP+1`: Control Register.
     - `FINISH_CALL_N`, `FINISH_CALL_N_APPLY`, `FINISH_CALL_TOS`, `FINISH_CALL_TOS_APPLY` (lines 874–925):
       Calculates `new_fp = sp - (n_args + 1 + extra_arg)`, `new_lp = if is_apply { sp } else { sp + 1 }`, `arg_size = new_lp - new_fp`, `caller_frame_size = new_fp - self.state.fp`. Updates `new_fp` continuation header with the caller's return PC, stores packed control bits, and branches to `reg::CONTINUATION`.
     - `RETURN_SINGLE` and `RETURN_MULTIPLE` (lines 927–985):
       Dynamically unpacks `caller_frame_size = (self.state.control >> 9) & 0xFF` and `arg_size = control_register.data() & 0xFF`, restoring `sp = fp - 1`, `fp = fp - caller_frame_size`, `lp = fp + arg_size`, `pc = continuation`, and `control = control_register`.
   - **Branch Opcode Pop Alignment (`ibranchcond` matrix)**:
     Branch instructions (`0o060..=0o077`) correctly evaluate `pop_count` based on condition and branch type:
     - `BRANCH_FALSE_AND_NO_POP`: pops 0 on branch, 1 on fallthrough.
     - `BRANCH_FALSE_NO_POP`: pops 0 always.
     - `BRANCH_FALSE_ELSE_EXTRA_POP`: pops 1 on branch, 2 on fallthrough.
     - `BRANCH_FALSE_EXTRA_POP`: pops 2 always.
   - **Authentic Lisp CAR/CDR Semantics**:
     In `op::CAR`, `op::CDR`, `op::SET_TO_CAR`, and `op::SET_TO_CDR`:
     Accessing `car` or `cdr` of a null/nil pointer, empty list, or cell with `CdrCode::Jump` yields canonical `Word::new(CdrCode::Next, DataType::Nil, 0)` rather than uninitialized `DataType::Null`.

3. **New Unit Tests Added to `cpu.rs`**:
   - `test_strict_nil_truthiness`: verifies `is_nil` is true only for `DataType::Nil`, false for `Null`, `Fixnum(0)`, and symbols.
   - `test_fullword_call_sequential_advancing`: verifies that `CallCompiledEven` with `CdrCode::Jump` advances sequentially in caller (`PC = call_pc.address + 1, Phase::Even`), does not branch immediately, records target in `reg::CONTINUATION`, pushes the 2-word header, and sets `cr.call-started`.
   - `test_two_word_stack_frame_finish_and_return`: tests the full lifecycle from `StartCall` -> push arguments -> `FinishCallN` -> `ReturnSingle`, verifying exact restoration of caller FP, LP, SP, PC, and TOS return value.
   - `test_branch_pop_matrix`: tests pop behavior under taken and not-taken conditions for `BranchFalse`, `BranchFalseAndNoPop`, and `BranchFalseElseExtraPop`.

4. **Test Suite Results**:
   Command: `nix develop --command cargo test --workspace`
   Output:
   - `ivory-core`: 0 tests
   - `ivory-disasm`: 2 passed; 0 failed
   - `ivory-rom`: 0 tests
   - `ivory-tape`: 5 passed; 0 failed
   - `xl1200-emu` (unit tests): 36 passed; 0 failed
   - `xl1200-emu` (`e2e_fep_tests` integration): 16 passed; 0 failed
   Total: 59 passed; 0 failed; 0 ignored; zero regressions.

5. **Cycle Stepping Results**:
   - Command: `nix develop --command cargo run --bin xl1200-emu -- -s 1000 --no-gui`
     Output: `[*] Batch stepping complete. Final cycle count: 1000` (executed past Cycle 470 cleanly without jumping into unmapped memory).
   - Command: `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 100 --no-gui`
     Output: `[*] Batch stepping complete. Final cycle count: 100`.

---

## 2. Logic Chain

1. **Premature Branching Resolution (Cycle 470 Blocker)**:
   - In earlier survey findings, word `0o0777473610` had tag `CallCompiledOddPrefetch` and `CdrCode::Jump`. The CPU previously treated `CdrCode::Jump` on fullword call instructions as an immediate branch to the operand, jumping into data table constants and reading zeroes from unmapped RAM at cycle 471.
   - By aligning with the authentic Ivory call model (`linux-vlm/c-emulator/emulator.c` lines 2831–2847 and `linux-vlm/alpha-emulator/ifunfull.as` lines 54–60), all fullword call instructions (`0o50..=0o57`) now execute as `START-CALL`: they prepare the 2-word header, set `CONTINUATION` to the callee, and advance sequentially to `current_pc.address + 1, Phase::Even` regardless of `CdrCode::Jump`.
   - Control transfer occurs only upon encountering `FINISH_CALL_*`, which resolves `new_fp`, saves the return PC into the caller's continuation, packs control bits, and branches to `CONTINUATION`.
   - Consequently, batch execution steps past Cycle 470 seamlessly (tested to 1,000 cycles).

2. **2-Word Stack Frame Header & Dynamic Restoration**:
   - Stack frame header at `FP` is exactly 2 words: `FP+0` (Continuation) and `FP+1` (Control Register).
   - In `FINISH_CALL_*`, `new_fp` is calculated as `sp - (n_args + 1 + extra_arg)`, ensuring `FP+0` points to Continuation and `FP+1` to Control Register.
   - On `RETURN_SINGLE` and `RETURN_MULTIPLE`, caller frame size is read from the active control register `(self.state.control >> 9) & 0xFF`, and the caller's argument size is read from the saved control register `control_register.data() & 0xFF`.
   - Restoration computes `sp = fp - 1`, `fp = fp - caller_frame_size`, `lp = fp + arg_size`, `control = control_register`, and `pc = continuation`.

3. **NIL Truthiness & List Operations**:
   - `is_nil` strictly checks `word.tag() == DataType::Nil`. `DataType::Null` and uninitialized memory evaluate as truthy.
   - List operations (`CAR`, `CDR`, `SET_TO_CAR`, `SET_TO_CDR`) return `DataType::Nil` on nil or null inputs and empty lists, ensuring list iteration and condition checking adhere strictly to Ivory architecture specifications.

---

## 3. Caveats

- **Kernel Memory Mapping in MacIvory Mode**:
  `test_tier1_cpu_reset_vector_execution` and `test_tier4_e2e_stepping_past_reset_vector` step against standalone `Device-PROM` (17,120 words). In full coprocessor mode, cross-PROM execution above word 17,120 into `IFEP-Kernel` is enabled by `LifeSupportManager::init` mapping `IFEP-Kernel` into RAM above `BOOT_ROM_START`.
- **Pre-existing Clippy Warnings in Non-Owned Crates**:
  `cargo clippy --all-targets` reports pre-existing warnings in `ivory-disasm`, `ivory-tape`, and `xl1200-emu` life support modules. Per workspace ownership rules, only `crates/xl1200-emu/src/cpu.rs` was touched. `cargo check --workspace` passes cleanly with zero warnings or errors.

---

## 4. Conclusion

Milestone 1 CPU Pipeline and Function Dispatch requirements are fully implemented, verified, and tested with zero regressions:
1. Sequential caller execution on fullword calls (`START-CALL`) without branching on `CdrCode::Jump`.
2. Authentic 2-word stack frame headers and dynamic frame restoration on `ReturnSingle` and `ReturnMultiple`.
3. Strict NIL truthiness (`is_nil`).
4. Branch pop count matrix alignment with `ibranchcond`.
5. CAR/CDR list semantics returning `DataType::Nil`.
6. Full test suite passing (59 tests across workspace).
7. Execution past Cycle 470 verified up to 1,000 cycles.

---

## 5. Verification Method

To independently verify these results:

1. **Run full workspace automated test suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   Expected: 59 tests pass across all crates (36 unit tests in `xl1200-emu`, 16 integration tests in `e2e_fep_tests`, 5 in `ivory-tape`, 2 in `ivory-disasm`).

2. **Run CPU unit tests specifically**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --lib cpu::tests
   ```
   Expected: 14 tests pass, including `test_strict_nil_truthiness`, `test_fullword_call_sequential_advancing`, `test_two_word_stack_frame_finish_and_return`, and `test_branch_pop_matrix`.

3. **Verify CPU stepping past Cycle 470**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- -s 500 -t --no-gui
   ```
   Expected: CPU executes through cycle 470 and completes 500 cycles without branching to unmapped addresses or executing zeroes.

4. **Verify 1,000 instruction stepping**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- -s 1000 --no-gui
   ```
   Expected: `Batch stepping complete. Final cycle count: 1000`.
