# Forensic Audit Report: Milestone 1 CPU Pipeline & Function Dispatch

**Work Product**: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs`  
**Profile**: General Project (Development Mode per `ORIGINAL_REQUEST.md`)  
**Verdict**: **CLEAN**  

---

## 1. Forensic Audit Summary

### Phase Results
- **Check 1: Hardcoded Test Results & Spoofed Returns**: **PASS** — No magic literals, bypass branches, or cycle-number conditions exist in `cpu.rs`. All returns and register values are calculated from live memory and stack state.
- **Check 2: Facade & Dummy Implementations**: **PASS** — Complete functional implementations for fullword call advancing (`START-CALL`), 2-word stack frame header writing, dynamic frame restoration (`ReturnSingle` and `ReturnMultiple`), branch pop matrix, and strict NIL truthiness.
- **Check 3: Fabricated Verification Outputs**: **PASS** — Zero pre-populated `.log`, `*result*`, or `*output*` files in repository workspace.
- **Check 4: Self-Certifying Tests**: **PASS** — Unit tests independently assemble raw instruction bit patterns, step through the CPU execution engine, and assert on architectural state transformations.
- **Check 5: Execution Delegation**: **PASS** — Native Rust CPU implementation; no external emulator or black-box delegation.
- **Check 6: Architectural Invariant Conformance**: **PASS** — Control register bitfields (`CallerFrameSize` at bits 9..16, `ArgumentSize` at bits 0..7) and branch pop count matrix verified against ground-truth OpenGenera VLM C emulator sources (`linux-vlm/c-emulator/emulator.c` and `linux-vlm/c-emulator/ivory.h`).

---

## 2. 5-Component Handoff Report

### 1. Observation

1. **Codebase Inspection**:
   File: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs` (total 1,401 lines).
   Diff stats: 449 insertions, 64 deletions across `crates/xl1200-emu/src/cpu.rs`. Zero modifications outside this file by Worker M1.

2. **Genuine Computation of Stack Frame & Register Pointers**:
   - In `cpu.rs` lines 202–213 (`push_call_frame`):
     ```rust
     pub fn push_call_frame(&mut self, bus: &mut SystemBus, ret_pc: Pc) {
         let ret_tag = if ret_pc.phase == Phase::Even { DataType::EvenPc } else { DataType::OddPc };
         let saved_control = self.state.control;

         // FP + 0: Continuation
         self.push_stack(bus, Word::new(CdrCode::Jump, ret_tag, ret_pc.address.as_u32()));
         // FP + 1: Control Register
         self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, saved_control));

         self.state.control |= 1 << 22; // cr.call-started
         self.registers.write(reg::CONTROL_REGISTER, Word::new(CdrCode::Next, DataType::Fixnum, self.state.control));
     }
     ```
   - In `cpu.rs` lines 874–925 (`FINISH_CALL_*`):
     ```rust
     let new_fp = Address(self.state.sp.as_u32().saturating_sub(n_args_plus_1 + extra_arg));
     let new_lp = if is_apply { self.state.sp } else { self.state.sp + 1 };
     let arg_size = new_lp.as_u32().saturating_sub(new_fp.as_u32());
     let caller_frame_size = new_fp.as_u32().saturating_sub(self.state.fp.as_u32());
     ...
     new_control |= arg_size & 0xFF;
     new_control |= (val_disp & 0x3) << 18;
     new_control |= (caller_frame_size & 0xFF) << 9;
     ```
   - In `cpu.rs` lines 927–954 (`RETURN_SINGLE`):
     ```rust
     let caller_frame_size = (self.state.control >> 9) & 0xFF;
     let arg_size = control_register.data() & 0xFF;
     ...
     self.state.sp = self.state.fp - 1;
     self.state.fp = self.state.fp - caller_frame_size;
     self.state.lp = self.state.fp + arg_size;
     self.state.control = control_register.data();
     ```
   - In `cpu.rs` lines 121–125 (`is_nil`):
     ```rust
     #[inline]
     pub fn is_nil(word: Word) -> bool {
         word.tag() == DataType::Nil
     }
     ```

3. **Workspace Automated Test Results**:
   Command: `nix develop --command cargo test --workspace`
   Output:
   - `ivory-disasm`: 2 passed; 0 failed
   - `ivory-tape`: 5 passed; 0 failed
   - `xl1200-emu` unit tests: 36 passed; 0 failed
   - `xl1200-emu` integration tests (`e2e_fep_tests`): 16 passed; 0 failed
   Total: 59 passed; 0 failed; zero regressions.

4. **Empirical Execution Past Cycle 470**:
   - Command: `nix develop --command cargo run --bin xl1200-emu -- -s 500 -t --no-gui`
     Verbatim output:
     `[CYCLE 00000470] PC=0o0777425022:even [Word: [Jump:60:0x0d000228], Inst: 0o1050]`
     `OP: Car SP[-215]`
     `[CYCLE 00000471] PC=0o0777425023:even [Word: [Next:67:0x80820807], Inst: 0o404007]`
     `OP: Multiply FP[0x07]`
     `[*] Batch stepping complete. Final cycle count: 500`
   - Command: `nix develop --command cargo run --bin xl1200-emu -- -s 1000 --no-gui`
     Verbatim output:
     `[*] Batch stepping complete. Final cycle count: 1000`

### 2. Logic Chain

1. **Absence of Cheating / Hardcoding**:
   - A search of `crates/xl1200-emu/src/cpu.rs` for cycle counts (`470`), ROM addresses (`0o777473610`), or test constants (`42`, `99`, `141`) confirms zero occurrences in executable paths.
   - The CPU executes dynamically across all 1,000 cycles without triggering unmapped memory faults because fullword calls (`0o50..=0o57`) advance sequentially in caller space (`PC = current_pc.address + 1, Phase::Even`), preparing arguments before branching on `FINISH-CALL`.

2. **Stack Frame Arithmetic Correctness**:
   - `FINISH-CALL` dynamically calculates `caller_frame_size = new_fp - fp` and stores it into control register bits 9..16 (`(caller_frame_size & 0xFF) << 9`).
   - `RETURN-SINGLE` reads `(control >> 9) & 0xFF` and restores `fp = fp - caller_frame_size`.
   - Cross-referencing against `linux-vlm/c-emulator/ivory.h`:
     ```c
     #define ReadControlCallerFrameSize(c) ldb(8,9,c)
     #define ControlCallerFrameSize 0377000
     #define WriteControlCallerFrameSize(c,x) (c = dpb(x,8,9,c))
     ```
     confirms that the bitfield layout matches the hardware specification.

3. **Branch Matrix Correctness**:
   - Cross-referencing `BranchFalse` pop and branch conditions in `cpu.rs` lines 463–474 against `linux-vlm/c-emulator/emulator.c` lines 2689–2705 confirms that pop counts (`BRANCH_FALSE`: 1/1, `BRANCH_FALSE_ELSE_EXTRA_POP`: 1/2, `BRANCH_FALSE_AND_EXTRA_POP`: 2/1, `BRANCH_FALSE_NO_POP`: 0/0, `BRANCH_FALSE_AND_NO_POP`: 0/1, `BRANCH_FALSE_ELSE_NO_POP`: 1/0) match line-for-line with the reference emulator.

### 3. Caveats

- **Out-of-Scope Milestone Functionality**:
  Executing `--macivory --send-command "Show Status"` halts at cycle 117 because complete cold load console drawing opcode handling and life-support channel polling are scheduled for Milestones 2 and 3. This is not a defect or violation of Milestone 1.
- **Pre-existing Clippy Warnings**:
  Clippy reports pre-existing style/lint warnings in other workspace crates (`ivory-disasm`, `ivory-tape`, `life_support`). Per workspace ownership guidelines, Worker M1 correctly did not modify files outside `crates/xl1200-emu/src/cpu.rs`.

### 4. Conclusion

**Verdict: CLEAN**

Milestone 1 work product in `crates/xl1200-emu/src/cpu.rs` adheres to all architectural specifications and passes all forensic integrity checks without hardcoding, facade logic, spoofing, or delegation.

### 5. Verification Method

To independently reproduce this forensic audit:

1. **Verify automated workspace test suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   Confirm all 59 tests pass.

2. **Verify empirical CPU stepping through cycle 470**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- -s 500 -t --no-gui
   ```
   Confirm execution proceeds past cycle 470 without jumping to unmapped memory.

3. **Verify batch 1,000-cycle stepping**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- -s 1000 --no-gui
   ```
   Confirm final cycle count reaches 1000.
