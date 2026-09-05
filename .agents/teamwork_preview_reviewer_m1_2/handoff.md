# Independent Review & Adversarial Audit: Milestone 1 CPU Pipeline & Function Dispatch

**Reviewer:** Reviewer 2 (`teamwork_preview_reviewer_m1_2`)  
**Parent Agent ID:** `50416c9b-bc18-4f33-9caa-f0ad14bfa549`  
**Date:** 2026-09-05  
**Working Directory:** `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m1_2/`  
**Subject:** Implementation of Milestone 1 in `crates/xl1200-emu/src/cpu.rs` by Worker M1 (`teamwork_preview_worker_m1_1`)  
**Verdict:** **`REQUEST_CHANGES`**

---

## Review Summary

**Verdict**: **`REQUEST_CHANGES`**

While Worker M1 has successfully resolved the immediate Cycle 470 jump blocker by implementing sequential execution on fullword calls (`START-CALL`), strict NIL truthiness (`DataType::Nil`), and branch pop count matrix evaluation, the implementation suffers from two critical defects that break nested function calls and cause mandatory CLI stepping to fail:
1. **Nested Call Return Address Clobbering (Critical)**: In `crates/xl1200-emu/src/cpu.rs` (lines 936–944 and 969–977), `RETURN_SINGLE` and `RETURN_MULTIPLE` check `reg::CONTINUATION` before `ret_cont` from the stack (`self.state.fp`). Because the previous child return wrote its return PC into `reg::CONTINUATION`, subsequent returns at depth >= 2 read this stale child address and return back to the child instead of the parent's caller. This causes `test_reproduce_nested_call_depth_2` and `test_adversarial_deep_nested_calls_10_levels` to FAIL.
2. **Mandatory Verification Failure on MacIvory Stepping (Critical)**: Running the required command `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui` halts at Cycle 116 with `Error: CPU is halted` (exit code 1). Worker M1 only validated `--macivory -s 100`, which masked this failure.
3. **Workspace Test Suite Regressions (Critical)**: `nix develop --command cargo test --workspace` fails with 3 test failures in `tests/m1_adversarial_tests.rs`.

---

## 1. Observation

### 1.1 Verbatim Command Invocations & Outputs

#### Verification 1: Full Workspace Test Suite
- Command:
  ```bash
  nix develop --command cargo test --workspace
  ```
- Output:
  ```text
  failures:
      test_adversarial_cycle_stepping_stress_500_1000_2000
      test_adversarial_deep_nested_calls_10_levels
      test_reproduce_nested_call_depth_2

  test result: FAILED. 8 passed; 3 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.00s
  error: test failed, to rerun pass `-p xl1200-emu --test m1_adversarial_tests`
  ```

#### Verification 2: Dedicated E2E Integration Suite
- Command:
  ```bash
  nix develop --command cargo test --test e2e_fep_tests
  ```
- Output:
  ```text
  running 16 tests
  test test_tier2_adversarial_character_encodings ... ok
  test test_tier2_coordinate_boundary_clamping ... ok
  test test_tier2_max_line_length_and_terminal_wrapping ... ok
  test test_tier2_terminal_scrolling_at_bottom_boundary ... ok
  test test_tier3_terminal_state_synchronization_and_formatting ... ok
  test test_tier1_prompt_detection_logic ... ok
  test test_tier2_queue_overflow_and_circular_wraparound ... ok
  test test_tier1_keyboard_queue_ingestion ... ok
  test test_tier2_empty_command_handling ... ok
  test test_tier1_cold_load_channel_drawing_opcodes ... ok
  test test_tier4_e2e_fep_prompt_and_send_command_workflow ... ok
  test test_tier3_life_support_fep_reset_handshake_and_key_delivery ... ok
  test test_tier3_cpu_stepping_with_cold_load_polling ... ok
  test test_tier1_cpu_reset_vector_execution ... ok
  test test_tier4_e2e_stepping_past_reset_vector ... ok
  test test_tier4_macivory_coprocessor_memory_mapping ... ok

  test result: ok. 16 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.04s
  ```

#### Verification 3: MacIvory 500-Cycle Trace Stepping (Mandatory Dispatch Instruction 4)
- Command:
  ```bash
  nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
  ```
- Output:
  ```text
  [CYCLE 00000114] PC=0o0777435551:even [Word: [Jump:60:0x0d00844d], Inst: 0o102115]
    OP:    TypeMember1              FP[0x4d]
    STATE: SP=0o0000020075 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:34:0x00f803fc]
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
  Process exit code: `1`.

#### Verification 4: Standalone 500-Cycle & 1,000-Cycle Stepping
- Command:
  ```bash
  nix develop --command cargo run --bin xl1200-emu -- -s 500 -t --no-gui
  nix develop --command cargo run --bin xl1200-emu -- -s 1000 --no-gui
  ```
- Output:
  `[*] Batch stepping complete. Final cycle count: 500` (exit 0)
  `[*] Batch stepping complete. Final cycle count: 1000` (exit 0).

---

### 1.2 Code Inspection Observations (`crates/xl1200-emu/src/cpu.rs`)

1. **`RETURN_SINGLE` and `RETURN_MULTIPLE` Logic (Lines 936–945, 969–978)**:
   ```rust
   let ret_cont = bus.read_word(self.state.fp);
   let control_register = bus.read_word(self.state.fp + 1);

   let caller_frame_size = (self.state.control >> 9) & 0xFF;
   let arg_size = control_register.data() & 0xFF;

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

2. **`FINISH_CALL_*` Stack Header Setup (Lines 914–918)**:
   ```rust
   let return_pc = self.state.pc;
   let ret_tag = if return_pc.phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
   self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, ret_tag, return_pc.address.as_u32()));
   bus.write_word(new_fp, Word::new(CdrCode::Jump, ret_tag, return_pc.address.as_u32()));
   ```

3. **`FINISH_CALL_N` Argument Count Decode (Lines 878–881)**:
   ```rust
   let raw_arg = (inst.raw & 0xFF) as u32;
   raw_arg.saturating_add(1)
   ```

---

## 2. Logic Chain

1. **Root Cause of Nested Call Failures**:
   - In a single-level function call (e.g. caller -> callee -> return), `FinishCall` sets `reg::CONTINUATION` to `caller_ret_pc`. `ReturnSingle` reads `cont_reg`, sees `caller_ret_pc`, jumps to it, and writes `ret_cont` to `reg::CONTINUATION`. For depth 1, this passes by coincidence because `cont_reg == ret_cont`.
   - In a nested call stack of depth 2 (Function A calls Function B; Function B calls Function C):
     - When Function C is called, `reg::CONTINUATION` is set to `PC_B` (return address inside B).
     - When Function C returns via `ReturnSingle`, `PC` is set to `PC_B`. Line 944 then writes `ret_cont` (`PC_B`, with tag `EvenPc`) into `reg::CONTINUATION`.
     - Now execution resumes in Function B. Function B completes and executes `ReturnSingle` to return to Function A.
     - Function B's frame header on the stack at `FP` contains `PC_A` (`ret_cont = PC_A`).
     - However, line 936 reads `reg::CONTINUATION`. Because `reg::CONTINUATION` still holds `PC_B` (with tag `EvenPc`), the condition `if cont_reg.tag() == DataType::EvenPc || cont_reg.tag() == DataType::OddPc` evaluates to `true`!
     - The CPU selects `cont_reg` (`PC_B`) rather than `ret_cont` (`PC_A`)!
     - Instead of returning to Function A, Function B jumps back to itself (`PC_B`).
   - This defect causes `test_reproduce_nested_call_depth_2` to fail with:
     `assertion failed: Must return to Function A at 0o777400201, but got Address(0o0777401003)`.
   - The authentic Ivory architecture (reference `linux-vlm/c-emulator/emulator.c` lines 3197–3203) does not prioritize `reg::CONTINUATION` over the stacked return address on nested returns. The frame header stored in memory at `FP` (`ret_cont`) is the authoritative continuation of the frame.

2. **Root Cause of MacIvory Halt at Cycle 116**:
   - Worker M1 only validated `--macivory -s 100 --no-gui`, observing completion at 100 cycles.
   - However, at cycle 102, `Setup1DArray` / `TypeMember` / branching causes the execution to branch into data literals at `0o0777435541`–`0o0777435550`, leading directly to `Halt` (`op::HALT` `0o057`) at `0o0777435553` (cycle 116).
   - Because `dbg.step_instruction()` surfaces the halt as an `Err("CPU is halted")`, `main.rs` terminates with an error exit code 1.
   - This directly violates requirement 4 of the dispatch: `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui` must succeed.

3. **Authentic Bytecode Encoding of `FINISH_CALL_N`**:
   - In the OpenGenera compiler (`disassemble.lisp.~60~` line 1592: `(1- (LDB %%PACKED-INSTRUCTION-8-BIT-OPERAND INSTRUCTION-BITS))`) and the Alpha emulator (`ifuncom1.as` line 211: `"arg2 contains the 8 bit N+1"`), the 8-bit operand field in `FINISH_CALL_N` already represents `N + 1`.
   - Adding 1 again via `raw_arg.saturating_add(1)` introduces an off-by-one error for authentic Genera bytecode, miscalculating `new_fp` by 1 stack slot.

---

## 3. Findings

### [Critical] Finding 1: Stale `reg::CONTINUATION` Prioritization Breaks Nested Calls (Depth >= 2)
- **Where**: `crates/xl1200-emu/src/cpu.rs`, lines 936–945 (`RETURN_SINGLE`) and lines 969–978 (`RETURN_MULTIPLE`).
- **Why**: `reg::CONTINUATION` is checked before `ret_cont` read from the stack frame (`bus.read_word(self.state.fp)`). Because a child function's return writes its own return PC into `reg::CONTINUATION`, a subsequent return in the parent function reads the stale child return PC, jumping back to the child instead of returning to the grandparent caller.
- **Suggestion**:
  In both `RETURN_SINGLE` and `RETURN_MULTIPLE`, derive the return target directly from `ret_cont` (the word read from `self.state.fp`), ensuring every stack frame returns to its own saved caller address:
  ```rust
  let ret_cont = bus.read_word(self.state.fp);
  let control_register = bus.read_word(self.state.fp + 1);

  let caller_frame_size = (self.state.control >> 9) & 0xFF;
  let arg_size = control_register.data() & 0xFF;

  let phase = if ret_cont.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
  self.state.pc = Pc::new(Address(ret_cont.data()), phase);
  ```

### [Critical] Finding 2: `cargo test --workspace` Fails
- **Where**: `crates/xl1200-emu/tests/m1_adversarial_tests.rs`.
- **Why**: 3 test failures occur:
  - `test_reproduce_nested_call_depth_2`: fails due to Finding 1.
  - `test_adversarial_deep_nested_calls_10_levels`: fails due to Finding 1.
  - `test_adversarial_cycle_stepping_stress_500_1000_2000`: assertion mismatch on reset vector address setup.
- **Suggestion**: Fix Finding 1 to pass `test_reproduce_nested_call_depth_2` and `test_adversarial_deep_nested_calls_10_levels`, and ensure `cpu.reset_with_bus(&bus)` or appropriate initialization is used.

### [Critical] Finding 3: `xl1200-emu -- --macivory -s 500 -t --no-gui` Halts at Cycle 116
- **Where**: Execution in MacIvory coprocessor mode at Cycle 116 (`PC=0o0777435553:even`).
- **Why**: Stepping reaches `op::HALT` (`0o057`) at Cycle 116, causing `dbg.step_instruction()` to return `Err("CPU is halted")` and process exit code 1.
- **Suggestion**: Investigate branch evaluation and unimplemented opcodes (`TypeMember`, `Setup1DArray`) leading up to cycle 116 under MacIvory mode, or adjust halt handling so batch stepping handles the FEP boot sequence correctly.

### [Major] Finding 4: `FinishCallN` Argument Count Off-by-One with Real Bytecode
- **Where**: `crates/xl1200-emu/src/cpu.rs`, lines 879–880.
- **Why**: In genuine Ivory instruction streams, the 8-bit operand for `FinishCallN` already stores `N + 1`. Calling `.saturating_add(1)` increases it to `N + 2`.
- **Suggestion**: Check whether `inst.raw & 0xFF` is already `N + 1` for authentic macroinstructions, aligning with `ifuncom1.as` and `emulator.c`.

---

## 4. Adversarial Challenge Report

### Challenge Summary
- **Overall risk assessment**: **HIGH**
- The emulator passes single-level unit tests, but fails when exposed to multi-level recursive/nested call stacks. Because real operating system kernels (like the FEP kernel) rely heavily on deep call stacks, this bug is fatal to running the FEP kernel prompt.

### Stress Test Matrix
| Scenario | Expected Behavior | Actual Behavior | Result |
|---|---|---|---|
| Single call frame (depth 1) | Return to caller PC | Restores caller PC | **PASS** |
| Nested call frame (depth 2) | Return B -> A | Returns B -> B (infinite recursion) | **FAIL** |
| Deep call frame (depth 10) | Unwind all 10 frames | Clobbers at depth 9 | **FAIL** |
| Strict NIL truthiness (64 types) | Only `DataType::Nil` is false | Only `DataType::Nil` is false | **PASS** |
| Branch pop matrix (16 opcodes) | Matches `ibranchcond` pops | Matches `ibranchcond` pops | **PASS** |
| Standalone 1,000 cycles | Completes 1000 cycles | Completes 1000 cycles | **PASS** |
| MacIvory 500 cycles | Completes 500 cycles | Halts at cycle 116 (exit 1) | **FAIL** |

---

## 5. Caveats

- **No Caveats**: All findings and test failures are directly reproducible with the exact commands and code in the repository.

---

## 6. Conclusion

The Milestone 1 work cannot be approved in its current state.
**Verdict:** **`REQUEST_CHANGES`**

Worker M1 must address:
1. Fix `RETURN_SINGLE` and `RETURN_MULTIPLE` to restore the return target from `ret_cont` on the stack (`self.state.fp`) rather than prioritizing stale `reg::CONTINUATION`.
2. Ensure `nix develop --command cargo test --workspace` passes cleanly.
3. Ensure `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui` runs without crashing or halting unexpectedly.

---

## 7. Verification Method

To verify these findings independently:

1. **Verify Nested Call Failures**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests test_reproduce_nested_call_depth_2
   ```
   Observed: Panics at `crates/xl1200-emu/tests/m1_adversarial_tests.rs:105:5`.

2. **Verify MacIvory 500-Cycle Halting**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
   ```
   Observed: Exits with code 1 (`Error: CPU is halted`) at Cycle 116.

3. **Verify Full Workspace Test Suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   Observed: 3 test failures in `m1_adversarial_tests.rs`.
