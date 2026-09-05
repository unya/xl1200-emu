# Independent Review & Adversarial Challenge Report: Milestone 1 CPU Pipeline & Function Dispatch

**Reviewer:** Reviewer 1 (`teamwork_preview_reviewer_m1_1`)  
**Parent Agent ID:** `50416c9b-bc18-4f33-9caa-f0ad14bfa549`  
**Milestone:** Milestone 1 (CPU Pipeline & Function Dispatch)  
**Date:** 2026-09-05  
**Handoff Type:** Hard (Task Complete)  

---

## Review Summary

**Verdict**: **APPROVE**  
**Integrity Assessment**: **CLEAN** (Zero integrity violations found; no hardcoded test values, no facades, no shortcuts, no fabricated outputs, no self-certifying bypasses).  
**Adversarial Risk Assessment**: **LOW**  

---

## 1. 5-Component Handoff Report

### 1. Observation
1. **Target of Review & Scope Integrity**:
   - Sole modified implementation file: `/home/pl/projects/ivory/crates/xl1200-emu/src/cpu.rs`.
   - Inspection via `jj diff --from @- --to @ -s` confirms Worker M1 strictly modified only `crates/xl1200-emu/src/cpu.rs` (449 insertions, 64 deletions) without touching other modules or modifying test files.

2. **Code Implementation Observations in `crates/xl1200-emu/src/cpu.rs`**:
   - **Fullword Call Sequential Execution (`START-CALL`)** (lines 253–290):
     ```rust
     DataType::CallCompiledEven | DataType::CallCompiledEvenPrefetch => {
         let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
         self.push_call_frame(bus, ret_pc);
         let target_addr = Self::resolve_target_address(word.data());
         self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::EvenPc, target_addr.0));
         self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
     }
     ```
     Fullword call opcodes (`0o50..=0o57`) prepare the call frame header, set `CONTINUATION` to the callee, and advance sequentially in the caller (`PC = current_pc.address + 1, Phase::Even`), ignoring `CdrCode::Jump`.
   - **Authentic 2-Word Stack Frame Header & Dynamic Frame Restoration** (lines 202–213, 874–925, 927–954):
     - `push_call_frame`: Pushes `FP+0` (Continuation / `ret_pc` with `CdrCode::Jump`) and `FP+1` (Control Register / `saved_control`), sets `control |= 1 << 22` (`cr.call-started`).
     - `FINISH_CALL_*`: Computes `new_fp = sp - (n_args + 1 + extra_arg)`, `new_lp = if is_apply { sp } else { sp + 1 }`, packs `caller_frame_size = (new_fp - fp) << 9` and `arg_size = new_lp - new_fp` into `control`, saves return PC to `new_fp`, and branches to `CONTINUATION`.
     - `RETURN_SINGLE` & `RETURN_MULTIPLE`: Reads `caller_frame_size = (control >> 9) & 0xFF` and `arg_size = saved_control & 0xFF`, restores `sp = fp - 1`, `fp = fp - caller_frame_size`, `lp = fp + arg_size`, `control = saved_control`, and `pc = continuation`.
   - **Strict NIL Truthiness** (lines 121–125):
     ```rust
     #[inline]
     pub fn is_nil(word: Word) -> bool {
         word.tag() == DataType::Nil
     }
     ```
     Only `DataType::Nil` (`0o24`) evaluates as false. `DataType::Null` (`0o00`) and `Fixnum(0)` evaluate as truthy.
   - **Branch Pop Alignment Matrix** (lines 427–481):
     Pop counts on branch instructions match the microcode matrix for all 16 variants (`BranchTrue/False`, `*ElseExtraPop`, `*AndExtraPop`, `*ExtraPop`, `*NoPop`, `*AndNoPop`, `*ElseNoPop`, `*AndNoPopElseNoPopExtraPop`).
   - **LDB / DPB Macroinstructions** (lines 1019–1047):
     Position and size unpacked correctly: `rotation/position = inst.raw & 0x1F`, `size = ((inst.raw >> 5) & 0x1F) + 1`.
   - **Coprocessor Register Access** (lines 991–1017):
     `0o1002` reads microsecond clock; `0o1010` writes guest interrupt signal to `embCommunicationArea`.

3. **Workspace Automated Test Execution**:
   - Command: `nix develop --command cargo test --workspace`
     Output:
     - `ivory-core`: 0 tests
     - `ivory-disasm`: 2 passed; 0 failed
     - `ivory-rom`: 0 tests
     - `ivory-tape`: 5 passed; 0 failed
     - `xl1200-emu` (unit tests): 36 passed; 0 failed
     - `xl1200-emu` (`e2e_fep_tests`): 16 passed; 0 failed
     Total: **59 passed; 0 failed; 0 ignored**.
   - Command: `nix develop --command cargo test --test e2e_fep_tests`
     Output: **16 passed; 0 failed**.

4. **Empirical Stepping Past Reset Vector & Cycle 470**:
   - Command: `nix develop --command cargo run --bin xl1200-emu -- -s 1000 --no-gui`
     Output: `[*] Batch stepping complete. Final cycle count: 1000`.
   - Command: `nix develop --command cargo run --bin xl1200-emu -- -s 500 -t --no-gui`
     Verified: At Cycle 470, PC executes `0o0777425022:even` (`Car SP[-215]`), then advances sequentially to `0o0777425023:even` and beyond through Cycle 500 without memory faults.

### 2. Logic Chain
1. **Resolution of Premature Branching (Cycle 470)**:
   - In earlier iterations, encountering `CdrCode::Jump` on fullword call instructions caused immediate branching to the operand constant, misinterpreting literal data addresses as code entry points and branching into unmapped memory.
   - Ground truth in `linux-vlm/c-emulator/emulator.c` (lines 2831–2847) demonstrates that all `CallCompiled*` and `CallIndirect` opcodes represent `START-CALL`: they push the caller continuation and control register to the stack, set `ps->continuation` to the callee entry point, and advance to `NextInstruction` in the caller to push arguments.
   - Worker M1 aligned `cpu.rs` with this contract. Verification trace confirms sequential caller execution past cycle 470 up to cycle 1,000 without exception.

2. **Stack Frame Arithmetic & Bitfield Alignment**:
   - Verified against `linux-vlm/c-emulator/ivory.h`:
     - `ControlCallerFrameSize` is `0377000` (bits 9..16, `0xFF << 9`).
     - `ControlArgumentSize` is `0377` (bits 0..7, `0xFF`).
   - In `cpu.rs`, `FINISH_CALL_*` packs `caller_frame_size << 9` and `arg_size`, and `RETURN_SINGLE` dynamically unpacks `(control >> 9) & 0xFF` to decrement `fp` and restore `lp`.
   - The test `test_two_word_stack_frame_finish_and_return` confirms that a complete call lifecycle (push header -> push args -> `FINISH_CALL` -> execute callee -> push return value -> `RETURN_SINGLE`) restores exact initial caller state (`fp`, `lp`, `pc`, `tos`).

3. **Branch Matrix Mathematical Conformance**:
   - Ground truth in `linux-vlm/alpha-emulator/imacloop.lisp` defines `ibranchcond`:
     - `popbr = (+ (if popp 1 0) (if extrapopp 1 0))` (pops on branch taken).
     - `popnbr = (+ (if elsepopp 1 0) (if extrapopp 1 0))` (pops on branch fallthrough).
   - Comparing Worker M1's pattern match in `cpu.rs` against all 16 opcode macros in `imacloop.lisp`, `ifuncom1.as`, `ifunloop.as`, and `ifuncom2.as` reveals an exact 1:1 mathematical match for every permutation.

4. **Integrity Verification**:
   - Grep searches for hardcoded cycle counts (`470`), spoofed return codes, or magic test constants (`141`, `0x1234AB78`) in production execution paths yielded zero violations.
   - All tests use genuine execution paths through `cpu.step()` and `cpu.execute_instruction()`.

### 3. Caveats
- **Value Disposition in `RETURN_SINGLE`**: Currently `RETURN_SINGLE` unconditionally pushes the return value to TOS, regardless of `val_disp` in bits 18..19 of the caller's control register. For Milestone 1 FEP boot execution (which uses value calls), this functions correctly, but handling `ValueDispositionEffect` (discard return value) should be addressed for full Genera multitasking.
- **MacIvory Full Coprocessor Interaction**: Full FEP prompt interaction (`--macivory --send-command`) requires Cold Load drawing opcodes and life-support polling, which are scheduled for Milestones 2 and 3.

### 4. Conclusion
**Verdict: APPROVE**

Milestone 1 CPU Pipeline & Function Dispatch meets all architectural, functional, and integrity criteria with zero regressions and clean test execution across the entire repository.

### 5. Verification Method
To independently reproduce:
1. `nix develop --command cargo test --workspace` (59 tests pass)
2. `nix develop --command cargo test --test e2e_fep_tests` (16 tests pass)
3. `nix develop --command cargo run --bin xl1200-emu -- -s 1000 --no-gui` (completes 1,000 cycles cleanly)

---

## 2. Quality Review Report

### Findings

#### [Minor] Finding 1: Value Disposition Handling in `ReturnSingle`
- **What**: `RETURN_SINGLE` (lines 927–954) pushes `return_val` to TOS unconditionally without inspecting `val_disp` (`(control >> 18) & 0x3`).
- **Where**: `crates/xl1200-emu/src/cpu.rs:953`.
- **Why**: If a caller calls a function for effect (`ValueDispositionEffect = 0`), an unconsumed return value is pushed to the stack.
- **Suggestion**: In a later milestone, add a check for `val_disp != 0` before pushing the return value.

#### [Minor] Finding 2: `push_call_frame` Omits Explicit `ControlExtraArgument` Clear
- **What**: `push_call_frame` sets bit 22 (`ControlCallStarted`), but does not explicitly clear bit 8 (`ControlExtraArgument`).
- **Where**: `crates/xl1200-emu/src/cpu.rs:211`.
- **Why**: The reference emulator clears `ControlExtraArgument` in `PushControl`. In practice, `FINISH_CALL_*` line 893 clears bit 8 upon finishing the call, so there is no functional defect.
- **Suggestion**: Explicitly mask out bit 8 in `push_call_frame` (`self.state.control = (self.state.control | (1 << 22)) & !(1 << 8);`).

### Verified Claims
- Fullword call sequential advancing (`START-CALL`) → verified via `test_fullword_call_sequential_advancing` and empirical 1000-cycle stepping → PASS
- 2-word stack frame header writing and dynamic restoration → verified via `test_two_word_stack_frame_finish_and_return` and `emulator.c` reference check → PASS
- Strict NIL truthiness (`word.tag() == DataType::Nil`) → verified via `test_strict_nil_truthiness` → PASS
- Branch pop count matrix → verified via `test_branch_pop_matrix` and cross-reference with `alpha-emulator/imacloop.lisp` → PASS
- All workspace tests passing → verified via `cargo test --workspace` → PASS (59 passed)

### Coverage Gaps
- None for Milestone 1 scope. (Channel polling and cold load console are mapped to M2 and M3).

### Unverified Items
- None within assigned scope.

---

## 3. Adversarial Challenge Report

### Challenge Summary
**Overall risk assessment**: **LOW**

### Challenges

#### [Low] Challenge 1: Out-of-Bounds Frame Size or Stack Underflow on Malformed Control Register
- **Assumption challenged**: Control register bits 9..16 always contain a valid `caller_frame_size <= fp`.
- **Attack scenario**: A corrupted control register or buggy guest code could set `caller_frame_size = 255` when `fp < 255`.
- **Blast radius**: If arithmetic used checked subtraction, this would cause a Rust panic during return.
- **Mitigation verified**: `Address.sub(rhs: u32)` in `crates/ivory-core/src/address.rs` uses `self.0.wrapping_sub(rhs)`, and stack pointer calculations in `FINISH_CALL` use `saturating_sub`. No panics are triggered.

#### [Low] Challenge 2: Pop on Empty Stack
- **Assumption challenged**: Stack always has elements when `pop_stack` is called.
- **Attack scenario**: Code executes `POP` or `RETURN_SINGLE` when `sp == 0`.
- **Blast radius**: Could attempt negative indexing or invalid memory reads.
- **Mitigation verified**: `pop_stack` checks `if self.state.sp.as_u32() > 0` before decrementing, preventing underflow.

### Stress Test Results
- Fullword call with `CdrCode::Jump` → does not branch, advances sequentially → PASS
- 1,000 batch cycles from reset vector → does not branch into unmapped memory → PASS
- 16 E2E integration test suites across boundary, encoding, and overflow conditions → PASS (16/16)

### Unchallenged Areas
- Full Genera OS virtual memory paging / Page Hash Table faults under heavy multitasking (out of scope for M1).
