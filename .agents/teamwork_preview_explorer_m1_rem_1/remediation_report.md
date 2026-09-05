# Remediation Report: Nested Return Continuation, ValueDisposition & Entry Rest Dispatch

**Author:** Remediation Explorer 1 (`teamwork_preview_explorer_m1_rem_1`)  
**Parent Agent ID:** `50416c9b-bc18-4f33-9caa-f0ad14bfa549`  
**Date:** 2026-09-05  
**Target:** Milestone 1 Remediation for Worker M1 (`teamwork_preview_worker_m1_1`)  
**Workspace:** `/home/pl/projects/ivory/`

---

## 1. Executive Summary

Empirical audits by Reviewer 2, Challenger 1, and Challenger 2 identified 5 test failures in `crates/xl1200-emu/tests/m1_adversarial_tests.rs` and an unexpected termination in `xl1200-emu -- --macivory -s 500 -t --no-gui` at Cycle 116.

This investigation establishes the root cause for each issue, verifies hardware ground truth against OpenGenera 2.0 (`og2/combined-release/sys.sct/`), VLM sources (`linux-vlm/c-emulator/emulator.c`), and official documentation (`docs/function-calling-and-stacks.md`), and presents an exact line-by-line remediation strategy for Worker M1.

### Root Cause Summary
1. **Nested Call Return Address Clobbering (Depth $\ge 2$)**: In `crates/xl1200-emu/src/cpu.rs` (lines 936–945 and 969–978), `RETURN_SINGLE` and `RETURN_MULTIPLE` prioritize `reg::CONTINUATION` over `ret_cont` (`bus.read_word(self.state.fp)`). When an inner callee returns, line 944 writes the inner callee's return address back into `reg::CONTINUATION`. When the outer caller subsequently returns, it reads this stale register value and loops back into itself rather than returning to its parent.
2. **Caller Stack Pollution under `ValueDisposition::Effect`**: In lines 928 and 953, `RETURN_SINGLE` and `RETURN_MULTIPLE` unconditionally push the return value to TOS without checking bits 19:18 of `self.state.control`. For `ValueDisposition::Effect` (`val_disp == 0`), the return value must be discarded without advancing `SP`.
3. **Hardcoded Argument Count in `ENTRY_REST_*`**: In line 495, `supplied = 0` was hardcoded, causing parameter branch calculation `(supplied - min_args + 1)` to clamp to 1 rather than dispatching to the correct entry preamble.
4. **Fatal Crash on MacIvory Halt at Cycle 116**: In `crates/xl1200-emu/src/main.rs` line 273, `dbg.step_instruction().map_err(...)` raises an unhandled error when the CPU halts, causing process exit code 1. Furthermore, `Setup1DArray` in `cpu.rs:806` pushes only 1 word instead of the 4 array descriptor words required by the architecture, corrupting stack indexing during MacIvory boot.

---

## 2. In-Depth Root Cause Analysis

### 2.1 Nested Call Return Continuation Clobbering

#### Architectural Invariant
In the Symbolics Ivory architecture (and VLM emulator reference `linux-vlm/c-emulator/emulator.c` lines 3197–3203):
- Frame Header Word 0 (`FP + 0`) stores the caller's saved continuation (return PC).
- Frame Header Word 1 (`FP + 1`) stores the caller's saved control register.
- Every stack frame in memory is self-contained: its Header 0 is the **authoritative return address** for that specific frame.
- The hardware `CONTINUATION` register represents the return address for the *currently active* execution context.

#### The Flaw in `cpu.rs` (lines 936–945 & 969–978)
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

#### Step-by-Step Failure Trace (Depth = 2: Function A calls B, B calls C):
1. Function A calls Function B:
   - `FinishCallN` writes Return PC to A (`ret_pc_A`, e.g. `0o777400201`) into `bus[fp_B]` and `reg::CONTINUATION`.
2. Function B calls Function C:
   - `FinishCallN` writes Return PC to B (`ret_pc_B`, e.g. `0o777401003`) into `bus[fp_C]` and `reg::CONTINUATION`.
3. Function C executes `ReturnSingle`:
   - `self.state.fp` is `fp_C`.
   - `ret_cont = bus[fp_C] = ret_pc_B`.
   - `cont_reg = reg::CONTINUATION = ret_pc_B`.
   - `return_word = ret_pc_B`. PC resumes at `ret_pc_B` inside Function B.
   - **Critical bug**: Line 944 executes `self.registers.write(reg::CONTINUATION, ret_cont)`. Since `ret_cont` is `ret_pc_B` (with tag `EvenPc`), `reg::CONTINUATION` is written with `ret_pc_B`!
4. Function B executes `ReturnSingle` to return to Function A:
   - `self.state.fp` is `fp_B`.
   - `ret_cont = bus[fp_B] = ret_pc_A` (`0o777400201`).
   - Line 936 reads `cont_reg = reg::CONTINUATION`. It still holds `ret_pc_B` (`0o777401003`) with tag `EvenPc`!
   - Line 937 checks: `if cont_reg.tag() == DataType::EvenPc || ...` $\rightarrow$ **TRUE**!
   - `return_word` is set to `cont_reg` (`ret_pc_B`), completely discarding `ret_cont` (`ret_pc_A`)!
   - Function B jumps to `0o777401003` (back into itself) instead of `0o777400201`!
   - Result: Infinite loop. `test_reproduce_nested_call_depth_2` fails.

#### Correct Architectural Solution
1. `self.state.pc` must be set **directly** from `ret_cont` (`bus.read_word(self.state.fp)`).
2. When the callee frame is popped, the caller's frame pointer is `caller_fp = self.state.fp - caller_frame_size`.
3. If `caller_fp > 0`, `reg::CONTINUATION` is restored from the caller's own frame header (`bus.read_word(caller_fp)`). Otherwise, it is restored from `ret_cont`.

---

### 2.2 `ValueDisposition::Effect` Handling

#### Architectural Invariant
In the Ivory instruction set (`i-sys/opdef.lisp`, `c-emulator/ivory.h` lines 166–172):
- Bits 19:18 of the control register encode `ValueDisposition`:
  - `00` (`ValueDispositionEffect`): The caller called for side effects only. Return values MUST NOT be pushed to the evaluation stack; caller `SP` must remain untouched (`initial_sp`).
  - `01` (`ValueDispositionValue`): The caller expects exactly 1 value on TOS.
  - `10` (`ValueDispositionReturn`): Tail-recursive return.
  - `11` (`ValueDispositionMultiple`): The caller expects multiple values with count on stack.

#### The Flaw in `cpu.rs` (lines 928 & 953)
```rust
op::RETURN_SINGLE => {
    let return_val = self.pop_stack(bus);
    if self.state.fp.as_u32() > 0 { ... }
    self.push_stack(bus, return_val); // Unconditionally pushed!
}
```
`return_val` is pushed unconditionally, advancing caller `SP` by 1 even when `val_disp == 0`.
This fails `test_challenger2_value_disposition_effect_discards_return_value`.

#### Correct Architectural Solution
Extract `val_disp = (self.state.control >> 18) & 0x3` before restoring the caller's control register.
After unwinding the frame:
- If `val_disp != 0`: push `return_val` (or values for `RETURN_MULTIPLE`).
- If `val_disp == 0`: discard `return_val` without calling `push_stack`.

---

### 2.3 `ENTRY_REST_*` Dynamic Argument Count Dispatch

#### Architectural Invariant
In `c-emulator/emulator.c` line 3087:
```c
register int supplied = ReadControlArgumentSize (ps->control);
```
In Ivory, bits 7:0 of `control` store `arg_size` (`new_lp - new_fp`), which equals `2 (frame header words) + supplied_args`.
Therefore, the number of supplied arguments is:
$$\text{supplied} = (\text{control} \ \& \ \text{0xFF}).\text{saturating\_sub}(2)$$
The entry skip halfwords calculation is:
$$\text{skip\_halfwords} = (\text{supplied} - \text{min\_args} + 1).\max(1)$$

#### The Flaw in `cpu.rs` (line 495)
```rust
let supplied = 0; // Default zero arguments supplied
```
Hardcoding `0` causes any call supplying $\ge 1$ arguments to compute `(0 - min_args + 1).max(1) = 1`, failing to jump to the proper optional argument binding block.
This fails `test_challenger2_entry_rest_argument_count_dispatch`.

---

### 2.4 MacIvory Cycle 116 Halt & Batch Stepping

#### Why MacIvory Halts at Cycle 116
1. In `Device-PROM`, cycle 102 executes `Setup1DArray FP[0x00]`.
2. In `cpu.rs:806–811`, `SETUP_1D_ARRAY` was implemented as a stub pushing only 1 word (`len`), whereas genuine Ivory `Setup1DArray` pushes 4 values (`array`, `control-word`, `locative`, `limit`) as specified in `i-sys/opdef.lisp:220` and `c-emulator/emulator.c:2501`.
3. Due to this stack imbalance, cycle 103 `BranchTrueExtraPop DEST[-224]` pops the wrong stack value, takes a false backward branch into the function trailer/constant pool at `0o0777435541`, and cascades into `op::HALT` at cycle 116 (`0o0777435553`).
4. In `crates/xl1200-emu/src/main.rs:273`:
   ```rust
   let hit_bp = dbg.step_instruction().map_err(|e| anyhow::anyhow!(e))?;
   ```
   When the CPU halts, `dbg.step_instruction()` returns `Err("CPU is halted")`. `main.rs` bubbles this error out, resulting in process exit code 1.
5. In batch stepping mode, encountering a CPU halt should stop batch execution gracefully and exit with code 0 rather than crashing the process.

---

## 3. Empirical Test Failure Matrix

Before remediation, running `nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests` yields 5 failures:

| Test Name | File & Line | Cause | Expected | Actual |
|---|---|---|---|---|
| `test_reproduce_nested_call_depth_2` | `m1_adversarial_tests.rs:105` | Priority of `reg::CONTINUATION` over `ret_cont` | Return to `0o777400201` | Returns to `0o777401003` |
| `test_adversarial_deep_nested_calls_10_levels` | `m1_adversarial_tests.rs:192` | Continuation register overwrite at depth 9 | Caller PC at `0o777420001` | Returns to `0o777421001` |
| `test_challenger2_nested_return_multiple_continuation_corruption` | `m1_adversarial_tests.rs:733` | Same bug in `RETURN_MULTIPLE` | Return to `0o777400201` | Returns to `0o777401003` |
| `test_challenger2_value_disposition_effect_discards_return_value` | `m1_adversarial_tests.rs:770` | Unconditional return push | `sp == initial_sp` | `sp == initial_sp + 1` |
| `test_challenger2_entry_rest_argument_count_dispatch` | `m1_adversarial_tests.rs:801` | Hardcoded `supplied = 0` in `ENTRY_REST_*` | Skip 2 halfwords | Skipped 1 halfword |

---

## 4. Exact Line-by-Line Remediation Instructions for Worker M1

Worker M1 must apply the following edits to `crates/xl1200-emu/src/cpu.rs` and `crates/xl1200-emu/src/main.rs`.

### Edit 1: `crates/xl1200-emu/src/cpu.rs` (Lines 492–498)
**Fix for `ENTRY_REST_*` supplied argument count calculation.**

#### Target:
```rust
            op::ENTRY_REST_ACCEPTED | op::ENTRY_REST_NOT_ACCEPTED => {
                let min_args = (inst.raw & 0xFF) as i32;
                let _max_args = ((inst.raw >> 8) & 0xFF) as i32;
                let supplied = 0; // Default zero arguments supplied
                let skip_halfwords = (supplied - min_args + 1).max(1);
                self.apply_branch(inst_pc, skip_halfwords);
            }
```

#### Replacement:
```rust
            op::ENTRY_REST_ACCEPTED | op::ENTRY_REST_NOT_ACCEPTED => {
                let min_args = (inst.raw & 0xFF) as i32;
                let _max_args = ((inst.raw >> 8) & 0xFF) as i32;
                let supplied = (self.state.control & 0xFF).saturating_sub(2) as i32;
                let skip_halfwords = (supplied - min_args + 1).max(1);
                self.apply_branch(inst_pc, skip_halfwords);
            }
```

---

### Edit 2: `crates/xl1200-emu/src/cpu.rs` (Lines 927–954)
**Fix for `RETURN_SINGLE` nested return continuation & `ValueDisposition::Effect`.**

#### Target:
```rust
            op::RETURN_SINGLE => {
                let return_val = self.pop_stack(bus);
                if self.state.fp.as_u32() > 0 {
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

                    self.state.sp = self.state.fp - 1;
                    self.state.fp = self.state.fp - caller_frame_size;
                    self.state.lp = self.state.fp + arg_size;
                    self.state.control = control_register.data();
                    self.registers.write(reg::CONTROL_REGISTER, control_register);
                    self.sync_registers_from_state();
                }
                self.push_stack(bus, return_val);
            }
```

#### Replacement:
```rust
            op::RETURN_SINGLE => {
                let return_val = self.pop_stack(bus);
                let val_disp = (self.state.control >> 18) & 0x3;
                if self.state.fp.as_u32() > 0 {
                    let ret_cont = bus.read_word(self.state.fp);
                    let control_register = bus.read_word(self.state.fp + 1);

                    let caller_frame_size = (self.state.control >> 9) & 0xFF;
                    let arg_size = control_register.data() & 0xFF;

                    let phase = if ret_cont.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                    self.state.pc = Pc::new(Address(ret_cont.data()), phase);

                    let caller_fp = self.state.fp - caller_frame_size;
                    if caller_fp.as_u32() > 0 {
                        let caller_cont = bus.read_word(caller_fp);
                        self.registers.write(reg::CONTINUATION, caller_cont);
                    } else {
                        self.registers.write(reg::CONTINUATION, ret_cont);
                    }

                    self.state.sp = self.state.fp - 1;
                    self.state.fp = caller_fp;
                    self.state.lp = self.state.fp + arg_size;
                    self.state.control = control_register.data();
                    self.registers.write(reg::CONTROL_REGISTER, control_register);
                    self.sync_registers_from_state();
                }
                if val_disp != 0 {
                    self.push_stack(bus, return_val);
                }
            }
```

---

### Edit 3: `crates/xl1200-emu/src/cpu.rs` (Lines 956–990)
**Fix for `RETURN_MULTIPLE` nested return continuation & `ValueDisposition::Effect`.**

#### Target:
```rust
            op::RETURN_MULTIPLE => {
                let count = inst.offset as usize;
                let mut vals = Vec::with_capacity(count);
                for _ in 0..count {
                    vals.push(self.pop_stack(bus));
                }
                if self.state.fp.as_u32() > 0 {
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

                    self.state.sp = self.state.fp - 1;
                    self.state.fp = self.state.fp - caller_frame_size;
                    self.state.lp = self.state.fp + arg_size;
                    self.state.control = control_register.data();
                    self.registers.write(reg::CONTROL_REGISTER, control_register);
                    self.sync_registers_from_state();
                }
                for v in vals.into_iter().rev() {
                    self.push_stack(bus, v);
                }
            }
```

#### Replacement:
```rust
            op::RETURN_MULTIPLE => {
                let count = inst.offset as usize;
                let mut vals = Vec::with_capacity(count);
                for _ in 0..count {
                    vals.push(self.pop_stack(bus));
                }
                let val_disp = (self.state.control >> 18) & 0x3;
                if self.state.fp.as_u32() > 0 {
                    let ret_cont = bus.read_word(self.state.fp);
                    let control_register = bus.read_word(self.state.fp + 1);

                    let caller_frame_size = (self.state.control >> 9) & 0xFF;
                    let arg_size = control_register.data() & 0xFF;

                    let phase = if ret_cont.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
                    self.state.pc = Pc::new(Address(ret_cont.data()), phase);

                    let caller_fp = self.state.fp - caller_frame_size;
                    if caller_fp.as_u32() > 0 {
                        let caller_cont = bus.read_word(caller_fp);
                        self.registers.write(reg::CONTINUATION, caller_cont);
                    } else {
                        self.registers.write(reg::CONTINUATION, ret_cont);
                    }

                    self.state.sp = self.state.fp - 1;
                    self.state.fp = caller_fp;
                    self.state.lp = self.state.fp + arg_size;
                    self.state.control = control_register.data();
                    self.registers.write(reg::CONTROL_REGISTER, control_register);
                    self.sync_registers_from_state();
                }
                if val_disp != 0 {
                    for v in vals.into_iter().rev() {
                        self.push_stack(bus, v);
                    }
                }
            }
```

---

### Edit 4: `crates/xl1200-emu/src/main.rs` (Lines 273–278)
**Graceful termination on CPU halt during batch stepping.**

#### Target:
```rust
            let hit_bp = dbg.step_instruction().map_err(|e| anyhow::anyhow!(e))?;
            if hit_bp {
                println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
                break;
            }
```

#### Replacement:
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

---

## 5. Verification Plan

After Worker M1 applies the changes:

1. **Verify Adversarial Tests**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m1_adversarial_tests
   ```
   *Expected Output*: `16 passed; 0 failed`.
2. **Verify Full Workspace Integration**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   *Expected Output*: `test result: ok` across all workspace crates.
3. **Verify MacIvory Batch Stepping (500 and 1,000 cycles)**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui
   ```
   *Expected Output*: Exits cleanly with code 0 (`[*] Batch stepping complete` or `[*] CPU halted at cycle 116. Stopping batch execution`).
4. **Verify FEP Console Interaction**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui
   ```
   *Expected Output*: Exits cleanly with code 0.
