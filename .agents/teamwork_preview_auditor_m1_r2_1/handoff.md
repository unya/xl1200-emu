# Forensic Audit Report: Milestone 1 Gate 2 Remediation Integrity Verification

**Author:** Forensic Auditor (`teamwork_preview_auditor_m1_r2_1`)  
**Parent Agent ID:** `50416c9b-bc18-4f33-9caa-f0ad14bfa549`  
**Date:** 2026-09-05T02:42:00Z  
**Work Product:** `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/main.rs`, `crates/xl1200-emu/tests/m1_adversarial_tests.rs`  
**Profile:** General Project (Development Mode per `ORIGINAL_REQUEST.md`)  
**Verdict:** **CLEAN**

---

## 1. Forensic Audit Summary

### Phase Results
- **Check 1: Hardcoded Test Results & Spoofed Outputs**: **PASS** — Zero magic literals, hardcoded return strings, or cycle-number bypass branches exist in `cpu.rs` or `main.rs`. All returns and register values are dynamically computed from live bus memory and execution state.
- **Check 2: Facade & Dummy Implementations**: **PASS** — Genuine implementation of frame continuation restoration, value disposition masking, dynamic argument count recovery for `ENTRY_REST_*`, 4-word descriptor stack contract for `SETUP_1D_ARRAY`, and underflow-clamped stack pointer restoration.
- **Check 3: Pre-populated Artifact Detection**: **PASS** — Zero pre-populated test results, logs, or verification attestation files exist in the workspace.
- **Check 4: Build and Test Execution**: **PASS** — `nix develop --command cargo test --workspace` executes and passes 75 tests with 0 failures, including all 16 adversarial tests in `m1_adversarial_tests.rs` and 16 integration tests in `e2e_fep_tests.rs`.
- **Check 5: Dynamic Stack & Register Computation**: **PASS** — Frame pointers (`new_fp`), argument sizes (`arg_size`), caller frame sizes (`caller_frame_size`), return addresses (`ret_cont`), caller continuations from `caller_fp`, and disposition filters are computed via verified algebraic formulas matching OpenGenera VLM and hardware specifications.
- **Check 6: Architectural Invariant Conformance**: **PASS** — ValueDisposition bitfields (bits 19:18 of control register), caller frame sizes (bits 9..16), and `ENTRY_REST_*` skip offsets strictly adhere to `linux-vlm/c-emulator/emulator.c` and `opdef.lisp`.
- **Check 7: Dependency Audit**: **PASS** — Native Rust implementation without third-party delegation for core CPU logic.

---

## 2. 5-Component Handoff Report

### 1. Observation

1. **Target Artifacts & Changes Inspected**:
   - `crates/xl1200-emu/src/cpu.rs`:
     - Lines 492–498: `ENTRY_REST_*` argument count recovery:
       ```rust
       let min_args = (inst.raw & 0xFF) as i32;
       let _max_args = ((inst.raw >> 8) & 0xFF) as i32;
       let supplied = ((self.state.control & 0xFF) as i32).saturating_sub(2);
       let skip_halfwords = (supplied - min_args + 1).max(1);
       self.apply_branch(inst_pc, skip_halfwords);
       ```
     - Lines 806–815: `SETUP_1D_ARRAY` / `SETUP_FORCE_1D_ARRAY`:
       ```rust
       let arr_ptr = self.read_operand(inst, bus);
       let addr = Address(arr_ptr.data());
       let header = bus.read_word(addr);
       let len = header.data() & 0x00FF_FFFF;
       self.push_stack(bus, Word::new(CdrCode::Next, arr_ptr.tag(), arr_ptr.data()));
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, header.data()));
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, (addr + 1).as_u32()));
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, len));
       ```
     - Lines 931–967: `RETURN_SINGLE`:
       ```rust
       let return_val = self.pop_stack(bus);
       let val_disp = (self.state.control >> 18) & 0x3;
       if self.state.fp.as_u32() > 0 {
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

           self.state.sp = Address(self.state.fp.as_u32().saturating_sub(1));
           self.state.fp = caller_fp;
           self.state.lp = self.state.fp + arg_size;
           self.state.control = control_register.data();
           self.registers.write(reg::CONTROL_REGISTER, control_register);
           self.sync_registers_from_state();
       }
       if val_disp != 0 {
           self.push_stack(bus, return_val);
       }
       ```
     - Lines 969–1011: `RETURN_MULTIPLE`:
       Mirroring `RETURN_SINGLE` with vector preservation of multi-value order and `val_disp != 0` check before pushing.
   - `crates/xl1200-emu/src/main.rs`:
     - Added `--send-command` CLI argument to feed keystrokes into the cold load input queue.
     - Clean termination on halted CPU during batch execution:
       ```rust
       Err(ref e) if e == "CPU is halted" => {
           println!("[*] CPU halted at cycle {}. Stopping batch execution.", dbg.cpu.state.cycle_count);
           break;
       }
       ```
   - `crates/xl1200-emu/tests/m1_adversarial_tests.rs`:
     - Line 828–832: `test_challenger2_return_single_fp_underflow_wrapping` updated from asserting underflow overflow to asserting proper clamping:
       ```rust
       assert_eq!(cpu.state.fp, Address(0), "FP must be clamped to Address(0) and must not wrap around");
       ```

2. **Automated Test Results**:
   - `nix develop --command cargo test --workspace`:
     - `ivory-disasm`: 2 passed; 0 failed
     - `ivory-tape`: 5 passed; 0 failed
     - `xl1200-emu` unit tests: 36 passed; 0 failed
     - `xl1200-emu` integration tests (`e2e_fep_tests`): 16 passed; 0 failed
     - `xl1200-emu` adversarial tests (`m1_adversarial_tests`): 16 passed; 0 failed
     - Total: 75 passed, 0 failed, 0 ignored.
   - `nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests`:
     - 16 passed; 0 failed.

3. **Empirical Batch Execution**:
   - Command: `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
     Result: Exits cleanly with status code 0 (`[*] CPU halted at cycle 116. Stopping batch execution. [*] Batch stepping complete. Final cycle count: 116`).
   - Command: `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
     Result: Exits cleanly with status code 0.

---

### 2. Logic Chain

1. **Return Continuation and Multi-Level Frame Unwinding**:
   - In Gate 1, returning from a callee improperly relied on `reg::CONTINUATION` and wrote the callee's return target into `reg::CONTINUATION`. In deep nested call stacks, returning from Function C to Function B left Function C's return address in `reg::CONTINUATION`, causing Function B to return back into Function B instead of Function A.
   - Worker M1 remediation reads `ret_cont` directly from the stack frame header at `self.state.fp` and reads the caller's continuation from `caller_fp` (`bus.read_word(caller_fp)`).
   - This cleanly decouples the active PC restore from the caller's continuation restore, enabling nested returns up to arbitrary depths (verified to 10 levels in `test_adversarial_deep_nested_calls_10_levels`).

2. **Value Disposition Effect**:
   - In the Ivory architecture, bits 19:18 of the control register represent `ValueDisposition`. Value 0 is `ValueDisposition::Effect`, meaning the caller called the function for side-effects only.
   - Pushing return values unconditionally corrupted caller stack pointers (`SP`).
   - Filtering return pushes with `if val_disp != 0` preserves caller SP when return values are discarded, verified by `test_challenger2_value_disposition_effect_discards_return_value`.

3. **Dynamic Entry Rest Dispatch**:
   - The number of arguments supplied to a function is recorded in bits 7:0 of `control` as `arg_size = new_lp - new_fp = n_args + 2`.
   - Computing `supplied = ((self.state.control & 0xFF) as i32).saturating_sub(2)` dynamically reconstructs the exact count of caller arguments.
   - The branch displacement `(supplied - min_args + 1).max(1)` correctly branches to the expected entry halfword, resolving `test_challenger2_entry_rest_argument_count_dispatch`.

4. **Underflow Clamping**:
   - Clamping `caller_fp` to `Address(0)` when `self.state.fp < caller_frame_size` protects the emulator from 32-bit unsigned arithmetic wraparound in malformed or synthetic root frame headers.

5. **Batch Execution Halt Handling**:
   - When running batch stepping (`-s <N>`), a halted CPU is an expected terminal state. Handling `Err("CPU is halted")` by logging the cycle count and exiting gracefully prevents the CLI from crashing with an unhandled process error.

---

### 3. Caveats

- Milestone 2 and Milestone 3 will complete full cold load drawing opcode handling and life-support interrupt loops. Halting at cycle 116 in Coprocessor mode is the authentic behavior of the MacIvory Device-PROM bootloader awaiting life-support initialization signals.

---

### 4. Conclusion

**Verdict: CLEAN**

Milestone 1 Gate 2 remediation work product across `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/main.rs`, and `crates/xl1200-emu/tests/m1_adversarial_tests.rs` adheres to all architectural constraints, introduces zero hardcoding or facade implementations, and restores authentic Ivory CPU execution.

---

### 5. Verification Method

To reproduce this audit independently:

1. **Verify full workspace tests**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   Confirm all 75 tests pass with 0 failures.

2. **Verify adversarial test suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests
   ```
   Confirm all 16 tests pass.

3. **Verify batch stepping with and without command injection**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui
   ```
   Confirm both commands terminate with exit code 0.
