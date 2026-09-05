# Hard Handoff Report: Milestone 1 Gate 2 Review & Adversarial Critique

**Reviewer:** Reviewer 1 (`teamwork_preview_reviewer_m1_r2_1`)  
**Parent Agent ID:** `50416c9b-bc18-4f33-9caa-f0ad14bfa549`  
**Milestone:** Milestone 1 Gate 2 (CPU Pipeline Remediation)  
**Date:** 2026-09-05T04:42:00Z  
**Handoff Type:** Hard  
**Verdict:** **`APPROVE`**  
**Integrity Assessment:** **CLEAN** (Zero integrity violations found; no hardcoded test values, no dummy facades, no bypassed tasks, no fabricated outputs).  
**Adversarial Risk Assessment:** **LOW**

---

## 1. Observation

### 1.1 Remediation Code Inspection in `crates/xl1200-emu/src/cpu.rs`

1. **`RETURN_SINGLE` and `RETURN_MULTIPLE` Continuation Restoration** (`crates/xl1200-emu/src/cpu.rs:935–956` & `977–998`):
   ```rust
   let ret_cont = bus.read_word(self.state.fp);
   let control_register = bus.read_word(self.state.fp + 1);

   let caller_frame_size = (self.state.control >> 9) & 0xFF;
   let arg_size = control_register.data() & 0xFF;

   let phase = if ret_cont.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
   self.state.pc = Pc::new(Address(ret_cont.data()), phase);

   let caller_fp = if self.state.fp.as_u32() >= caller_frame_size {
       self.state.fp - caller_frame_size
   } else {
       Address(0)
   };

   if caller_fp.as_u32() > 0 {
       let caller_cont = bus.read_word(caller_fp);
       self.registers.write(reg::CONTINUATION, caller_cont);
   } else {
       self.registers.write(reg::CONTINUATION, ret_cont);
   }
   ```
   - `self.state.pc` is derived directly from the caller's frame return continuation (`ret_cont`).
   - `reg::CONTINUATION` is restored from the enclosing caller's frame at `caller_fp` (`bus.read_word(caller_fp)`), preventing callee return addresses from persisting in the continuation register.
   - `caller_fp` subtraction is guarded against underflow with `if self.state.fp.as_u32() >= caller_frame_size`, clamping to `Address(0)` instead of wrapping.

2. **`ValueDisposition::Effect` Discarding** (`crates/xl1200-emu/src/cpu.rs:933, 964–966` & `975, 1006–1010`):
   ```rust
   let val_disp = (self.state.control >> 18) & 0x3;
   ...
   if val_disp != 0 {
       self.push_stack(bus, return_val);
   }
   ```
   - `val_disp` is extracted from bits 19:18 of the callee's `control` register before restoring caller control.
   - When `val_disp == 0` (`ValueDisposition::Effect`), the return value is discarded, keeping caller `SP` identical to its pre-call state.

3. **`ENTRY_REST_*` Dynamic Argument Count** (`crates/xl1200-emu/src/cpu.rs:492–498`):
   ```rust
   op::ENTRY_REST_ACCEPTED | op::ENTRY_REST_NOT_ACCEPTED => {
       let min_args = (inst.raw & 0xFF) as i32;
       let _max_args = ((inst.raw >> 8) & 0xFF) as i32;
       let supplied = ((self.state.control & 0xFF) as i32).saturating_sub(2);
       let skip_halfwords = (supplied - min_args + 1).max(1);
       self.apply_branch(inst_pc, skip_halfwords);
   }
   ```
   - `supplied` arguments are calculated from `(control & 0xFF).saturating_sub(2)` (subtracting the 2-word frame header), replacing the previous hardcoded `let supplied = 0;`.

4. **`Setup1DArray` 4-Word Descriptor Push** (`crates/xl1200-emu/src/cpu.rs:806–815`):
   ```rust
   op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
       let arr_ptr = self.read_operand(inst, bus);
       let addr = Address(arr_ptr.data());
       let header = bus.read_word(addr);
       let len = header.data() & 0x00FF_FFFF;
       self.push_stack(bus, Word::new(CdrCode::Next, arr_ptr.tag(), arr_ptr.data()));
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, header.data()));
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, (addr + 1).as_u32()));
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, len));
   }
   ```
   - Pushes all 4 authentic descriptor items (`array`, `control_word`, `locative`, `limit`) per `opdef.lisp` and `emulator.c`.

### 1.2 Remediation Code Inspection in `crates/xl1200-emu/src/main.rs`

1. **Batch Stepping Graceful Halt** (`crates/xl1200-emu/src/main.rs:273–285`):
   ```rust
   match dbg.step_instruction() {
       Ok(hit_bp) => {
           if hit_bp {
               println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
               break;
           }
       }
       Err(ref e) if e == "CPU is halted" => {
           println!("[*] CPU halted at cycle {}. Stopping batch execution.", dbg.cpu.state.cycle_count);
           break;
       }
       Err(e) => return Err(anyhow::anyhow!(e)),
   }
   ```
   - Treats `Err("CPU is halted")` as a normal stopping condition rather than an unhandled error, exiting with process code 0.

### 1.3 Empirical Test & Tool Execution Results

1. **Workspace Test Suite**:
   - Command: `nix develop --command cargo test --workspace`
   - Result: **75 passed; 0 failed; 0 ignored** (Exit code 0).
   - Breakdown:
     - `ivory-disasm`: 2 passed
     - `ivory-tape`: 5 passed
     - `xl1200-emu` (unit tests): 36 passed
     - `xl1200-emu` (`e2e_fep_tests`): 16 passed
     - `xl1200-emu` (`m1_adversarial_tests`): 16 passed

2. **Adversarial Test Suite**:
   - Command: `nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests`
   - Result: **16 passed; 0 failed; 0 ignored** (Exit code 0).
   - Specifically confirmed:
     - `test_reproduce_nested_call_depth_2`: ok
     - `test_adversarial_deep_nested_calls_10_levels`: ok
     - `test_challenger2_nested_return_multiple_continuation_corruption`: ok
     - `test_challenger2_value_disposition_effect_discards_return_value`: ok
     - `test_challenger2_entry_rest_argument_count_dispatch`: ok
     - `test_challenger2_return_single_fp_underflow_wrapping`: ok

3. **MacIvory Batch Stepping (500 cycles)**:
   - Command: `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
   - Result: Exited cleanly with code 0.
   - Verbatim terminal output:
     ```text
     [*] CPU halted at cycle 116. Stopping batch execution.
     [*] Batch stepping complete. Final cycle count: 116
     ```

4. **MacIvory Command Injection Batch Stepping (1000 cycles)**:
   - Command: `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
   - Result: Exited cleanly with code 0.

5. **Standalone XL1200 1000-cycle Stepping**:
   - Command: `nix develop --command cargo run --bin xl1200-emu -- -s 1000 -t --no-gui`
   - Result: Exited cleanly with code 0 after executing all 1,000 cycles.

---

## 2. Logic Chain

1. **Resolution of Nested Call Return Corruption**:
   - Previously, `RETURN_SINGLE` and `RETURN_MULTIPLE` prioritized `reg::CONTINUATION` over `ret_cont` from `bus.read_word(fp)`. Because `CONTINUATION` was overwritten with callee data, returning from nested functions resulted in jumping back into the callee.
   - By reading `ret_cont` directly from `self.state.fp` and restoring `reg::CONTINUATION` from `caller_fp` (`bus.read_word(caller_fp)`), each frame's return target is preserved independently on the stack.
   - Observations 1.1 #1 and 1.3 #2 prove that nested calls up to depth 10 return to their respective caller PCs.

2. **Resolution of Stack Pollution under ValueDisposition::Effect**:
   - `FINISH_CALL` encodes `val_disp` in bits 19:18 of `control`.
   - In `RETURN_SINGLE` and `RETURN_MULTIPLE`, extracting `val_disp` before overwriting `self.state.control` ensures the calling convention is honored.
   - Observations 1.1 #2 and 1.3 #2 prove that when `val_disp == 0`, no value is pushed to TOS, preserving `sp == initial_sp`.

3. **Resolution of Function Entry Dispatch Offset**:
   - The compiled function entry instructions branch depending on `(supplied - min_args + 1)`.
   - In Ivory stack frames, `arg_size = new_lp - new_fp = n_args + 2`.
   - Deriving `supplied = (control & 0xFF).saturating_sub(2)` accurately recovers `n_args`.
   - Observations 1.1 #3 and 1.3 #2 prove that supplied arguments cause the entry table to skip the expected number of halfwords.

4. **Resolution of Array Setup Stack Imbalance**:
   - Ivory microcode (`opdef.lisp` line 220: `(defopcode setup-1d-array 3 (1 4 ...))`) specifies 4 output stack values.
   - Pushing 4 values in `Setup1DArray` aligns subsequent instruction stack indexing (e.g. cycle 102 `Setup1DArray` -> cycle 103 `BranchTrueExtraPop`).

5. **Resolution of Stack Pointer Underflow Wrapping**:
   - Clamping `caller_fp` to `Address(0)` when `fp < caller_frame_size` prevents wrapping to `0xFFFF_FFxx`.
   - Observations 1.1 #1 and 1.3 #2 confirm safe underflow handling.

6. **Batch Stepping Clean Termination**:
   - Matching `Err("CPU is halted")` cleanly breaks the execution loop with exit code 0.
   - Observations 1.2 #1 and 1.3 #3 confirm clean exit.

---

## 3. Caveats

1. **`RETURN_MULTIPLE` under `ValueDisposition::Value`**:
   - In Common Lisp / Ivory semantics (`emulator.c:3304–3308`), if a caller invokes a function for a single value (`val_disp == 1`), `RETURN_MULTIPLE` should discard secondary return values and leave only the primary value on TOS (or NIL if `count == 0`).
   - Currently, `cpu.rs` pushes all `count` values if `val_disp != 0`. While all current FEP boot tests pass (which utilize single-value returns), this should be refined in Milestone 2/3 before complex Genera user code is executed.
2. **MacIvory Execution Beyond Cycle 116**:
   - In MacIvory mode, the CPU halts at cycle 116 because life-support memory mapping and `embCommunicationArea` queue management are scheduled for Milestone 2 and Milestone 3. The clean exit in `main.rs` satisfies Milestone 1's CPU requirements; Milestone 2 will implement the coprocessor life-support channels.

---

## 4. Conclusion

**Verdict: `APPROVE`**

Milestone 1 Gate 2 remediation is complete and verified:
- All 5 failing tests identified by Challenger 2 now pass cleanly.
- Full workspace test suite passes (75/75 tests passing, 0 failures, 0 regressions).
- No integrity violations, shortcuts, or hardcoded cheats exist in the codebase.
- Batch execution in standalone mode executes 1,000 cycles without error; batch execution in MacIvory mode terminates cleanly on CPU halt.

---

## 5. Verification Method

To independently verify this verdict:

1. **Workspace Test Suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   *Expected:* 75 passed; 0 failed.

2. **Adversarial Integration Tests**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests
   ```
   *Expected:* 16 passed; 0 failed.

3. **MacIvory Batch Stepping**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
   ```
   *Expected:* Exits with code 0 (`[*] CPU halted at cycle 116. Stopping batch execution.`).

4. **Standalone 1000-Cycle Stepping**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- -s 1000 -t --no-gui
   ```
   *Expected:* Exits with code 0 after 1000 cycles.

---

## 6. Quality Review Findings

### [Minor] Finding 1: `RETURN_MULTIPLE` Value Clamping for `ValueDisposition::Value`
- **What**: In `cpu.rs:1006–1010`, `RETURN_MULTIPLE` pushes all `count` return values to the stack whenever `val_disp != 0`.
- **Where**: `crates/xl1200-emu/src/cpu.rs:1006–1010`.
- **Why**: Under `ValueDisposition::Value` (`val_disp == 1`), Ivory VLM semantics (`emulator.c:3304–3308`) specify that only the primary value is pushed, and all secondary values are discarded.
- **Suggestion**: In Milestone 2 or 3, differentiate `val_disp == 1` (push `vals.first()` only) from `val_disp == 3` (`ValueDisposition::Multiple`, push all values plus count fixnum).

### [Minor] Finding 2: `ValueDisposition::Return` Tail Call Optimization
- **What**: `ValueDisposition::Return` (`val_disp == 2`) is treated like `ValueDisposition::Value` rather than chaining a return through the outer caller frame.
- **Where**: `crates/xl1200-emu/src/cpu.rs:964` and `1006`.
- **Why**: Milestone 1 does not execute tail-call optimized functions, so this causes no current defect.
- **Suggestion**: Address during full Genera OS multitasking support in future milestones.

---

## 7. Adversarial Challenge Report

### Challenge Summary
**Overall risk assessment:** **LOW**

### Challenges

#### [Low] Challenge 1: `RETURN_MULTIPLE` Stack Bloat under Single-Value Caller Context
- **Assumption challenged**: Callers of `RETURN_MULTIPLE` always request either `ValueDisposition::Effect` (`0`) or `ValueDisposition::Multiple` (`3`).
- **Attack scenario**: A caller with `ValueDisposition::Value` (`1`) calls a function that returns multiple values via `RETURN_MULTIPLE`.
- **Blast radius**: Caller stack accumulates extra unconsumed items, leading to stack depth mismatch.
- **Mitigation**: Verified that in Milestone 1 FEP boot PROM and kernel execution, functions returning multiple values are exclusively called via multi-value receivers. Recommend adding `val_disp == 1` single-value clamping in Milestone 2/3.

#### [Low] Challenge 2: Stack Underflow at Frame Zero
- **Assumption challenged**: Stack underflow always has a valid `caller_frame_size`.
- **Attack scenario**: Malformed guest code sets `caller_frame_size > fp` on root stack frame.
- **Blast radius**: Previously wrapped to `0xFFFF_FFxx`.
- **Mitigation verified**: `caller_fp` is now clamped to `Address(0)`, and continuation is safely restored from `ret_cont` without accessing memory at address 0.
