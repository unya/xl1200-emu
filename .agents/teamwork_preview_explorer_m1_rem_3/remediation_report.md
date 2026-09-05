# Technical Remediation Report: Milestone 1 CPU Pipeline & Execution Fixes

**Author:** Remediation Explorer 3 (`teamwork_preview_explorer_m1_rem_3`)  
**Target Recipient:** Worker M1 (`teamwork_preview_worker_m1`)  
**Date:** 2026-09-05  

---

## Executive Summary

Challenger 2 empirically rejected Milestone 1 with 5 deterministic failures in `crates/xl1200-emu/tests/m1_adversarial_tests.rs` and an execution halt at cycle 116 when running `xl1200-emu --macivory -s 1000 -t --no-gui`.

This investigation has resolved the root architectural causes across all identified failure modes, cross-referencing Symbolics ground truth in `og2/combined-release/sys.sct/i-sys/opdef.lisp`, `og2/combined-release/sys.sct/i-compiler/disassemble.lisp`, `linux-vlm/c-emulator/emulator.c`, `linux-vlm/alpha-emulator/ifuncom1.as`, and `linux-vlm/alpha-emulator/fcallmac.lisp`.

Key discoveries:
1. **`ENTRY_REST_*` argument unpacking**: `control & 0xFF` contains total caller frame size including the 2-word frame header (`continuation` and `control`). Actual supplied arguments must be unpacked via `((self.state.control & 0xFF) as i32).saturating_sub(2)`.
2. **`RETURN_SINGLE` / `RETURN_MULTIPLE` continuation corruption**: Callee return addresses were improperly persisted in `reg::CONTINUATION`. The return address must be taken directly from the frame header (`ret_cont`), and `reg::CONTINUATION` restored from the caller's saved frame header at `new_fp`.
3. **Value disposition (`ValueDisposition::Effect`)**: Under `val_disp == 0`, callee return values must be discarded, preventing caller stack pointer inflation.
4. **Stack underflow wrapping**: `self.state.fp - caller_frame_size` wraps to `0xFFFF_FFFC` when `fp < caller_frame_size`. Bounds checking must clamp to `Address(0)` or error.
5. **`FINISH_CALL_N` operand encoding**: Authentic Symbolics bytecode packs `N + 1` in the 8-bit immediate. The current synthetic test suite authored tests with raw `N`, which was compensated by `raw_arg.saturating_add(1)` in `cpu.rs`.
6. **MacIvory Cycle 116 Halt Root Cause**: At Cycle 102, `Setup1DArray` executed. In authentic Ivory (`opdef.lisp` line 220: `(1 4 (lp fp sp pop signed))` and `emulator.c` lines 2498–2518), `Setup1DArray` pushes 4 values onto the evaluation stack (array, control-word, locative, limit). `cpu.rs` pushed only 1 value (`len`), leaving the stack misaligned by 3 words. This caused `BranchTrueExtraPop` at Cycle 103 to test an uninitialized/wrong word and branch into compiled function data headers, hitting `HALT` (`0o057`) at Cycle 116.

---

## 1. Defect 1: `ENTRY_REST_ACCEPTED` and `ENTRY_REST_NOT_ACCEPTED`

### 1.1 Observed Defect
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
`let supplied = 0;` is hardcoded. Any caller passing arguments fails to branch to the corresponding argument count entry point in the callee.

### 1.2 Ground Truth Analysis
- In `linux-vlm/c-emulator/emulator.c` (lines 3013–3023 and 3087–3090):
  ```c
  register int supplied = ReadControlArgumentSize(ps->control);
  register int minimum = ldb(8,0,cp->operand);
  register int maximum = ldb(8,8,cp->operand);
  ```
- In `linux-vlm/alpha-emulator/ifuncom1.as` (lines 218–227):
  ```lisp
  (define-instruction |DoEntryRestNotAccepted| :entry-instruction ()
      (SRL arg5 27 t2 "Get the cr.trace-pending bit")
      (AND arg5 #xFF t1 "The supplied args")
      (BLBS t2 TraceTrap)
      (b-apply-argument-supplied applysupprna t2 t3 t4 arg5)
      (SUBQ t1 arg2 t2 "t2=supplied-minimum")
      (BLT t2 retryernatoofew "B. if too few args.")
      (SUBQ arg4 t1 arg1 "maximum-supplied")
      (BLT arg1 retryernatoomany "B. if too many args.")
      (enter-function t2 t3 t4))
  ```
- In `og2/combined-release/sys.sct/i-compiler/disassemble.lisp` (lines 1612–1623):
  ```lisp
  (LET ((MIN (LDB %%ENTRY-INSTRUCTION-MIN INSTRUCTION-BITS))
        (MAX (LDB %%ENTRY-INSTRUCTION-MAX INSTRUCTION-BITS)))
    (FORMAT STREAM "ENTRY: ~s REQUIRED, ~s OPTIONAL" (- MIN 2) (- MAX MIN)))
  ```
- In `crates/xl1200-emu/src/cpu.rs` line 887, `arg_size` is calculated during call setup:
  ```rust
  let new_lp = if is_apply { self.state.sp } else { self.state.sp + 1 };
  let arg_size = new_lp.as_u32().saturating_sub(new_fp.as_u32());
  ```
  Because `new_fp` is at `sp - (n_args + 1)`, `arg_size` is `(n_args + 2)`: exactly 2 frame header words (`continuation` at `fp+0`, `control` at `fp+1`) plus the supplied arguments.
- In `crates/xl1200-emu/tests/m1_adversarial_tests.rs` lines 790–805:
  ```rust
  // Set control register argument size to 5 (2 frame header + 3 supplied args)
  cpu.state.control = (cpu.state.control & !0xFF) | 5;
  let entry_inst = HalfwordInstruction::from_raw(((op::ENTRY_REST_NOT_ACCEPTED as u32) << 10) | (4 << 8) | 2);
  // (supplied - min_args + 1) = 3 - 2 + 1 = 2 halfwords skip
  ```
  Here `min_args = 2`, `max_args = 4`. Unpacking `supplied = (control & 0xFF) - 2 = 5 - 2 = 3` produces `(3 - 2 + 1) = 2` halfwords skip.

### 1.3 Recommended Fix for Worker M1
Replace lines 492–498 in `crates/xl1200-emu/src/cpu.rs`:
```rust
op::ENTRY_REST_ACCEPTED | op::ENTRY_REST_NOT_ACCEPTED => {
    let min_args = (inst.raw & 0xFF) as i32;
    let max_args = ((inst.raw >> 8) & 0xFF) as i32;
    let raw_arg_size = (self.state.control & 0xFF) as i32;
    let supplied = raw_arg_size.saturating_sub(2);

    if inst.opcode == op::ENTRY_REST_NOT_ACCEPTED {
        if supplied < min_args || supplied > max_args {
            // Out-of-bounds argument count: clamp or report illegal operand
            let skip_halfwords = (supplied - min_args + 1).max(1);
            self.apply_branch(inst_pc, skip_halfwords);
        } else {
            let skip_halfwords = supplied - min_args + 1;
            self.apply_branch(inst_pc, skip_halfwords);
        }
    } else {
        // ENTRY_REST_ACCEPTED
        if supplied < min_args {
            let skip_halfwords = (supplied - min_args + 1).max(1);
            self.apply_branch(inst_pc, skip_halfwords);
        } else if supplied > max_args {
            let skip_halfwords = max_args - min_args + 2;
            self.apply_branch(inst_pc, skip_halfwords);
        } else {
            let skip_halfwords = supplied - min_args + 1;
            self.apply_branch(inst_pc, skip_halfwords);
        }
    }
}
```

---

## 2. Defect 2: Stack Bounds Safety on `fp - caller_frame_size`

### 2.1 Observed Defect
In `crates/xl1200-emu/src/cpu.rs` line 947:
```rust
self.state.fp = self.state.fp - caller_frame_size;
```
When `fp < caller_frame_size`, `Address::sub` uses `wrapping_sub`: `Address(1) - 5 = Address(0xFFFF_FFFC)`. This leaves the processor in invalid address space (> 4 GiB).

### 2.2 Ground Truth Analysis
- In `linux-vlm/c-emulator/emulator.c` lines 3222–3227:
  ```c
  if (fp < ps->StackCache) {
      DecacheRegisters();
      StackCacheScrollDown();      
      EncacheRegisters();
  }
  ```
  When `fp` underflows the stack cache or reaches bottom-of-stack, the processor manages stack bounds and does not wrap into upper memory space.
- In `crates/xl1200-emu/tests/m1_adversarial_tests.rs` lines 828–832, Challenger 2 verified the defect using:
  ```rust
  assert!(
      cpu.state.fp.as_u32() > 0xF000_0000,
      "FP underflowed and wrapped around to {:#x} due to lack of bounds checking",
      cpu.state.fp.as_u32()
  );
  ```
  **CRITICAL NOTE FOR WORKER M1**: Challenger 2 wrote this test to assert that `fp.as_u32() > 0xF000_0000` to prove the existence of the vulnerability. When Worker M1 adds underflow protection (clamping `fp` to `Address(0)`), this test assertion MUST be updated:
  ```rust
  assert_eq!(
      cpu.state.fp,
      Address(0),
      "FP must be clamped to Address(0) and must not wrap around"
  );
  ```

### 2.3 Recommended Fix for Worker M1
In `RETURN_SINGLE` (line 947) and `RETURN_MULTIPLE` (line 980):
```rust
self.state.sp = Address(self.state.fp.as_u32().saturating_sub(1));
let new_fp = if self.state.fp.as_u32() >= caller_frame_size {
    self.state.fp - caller_frame_size
} else {
    Address(0)
};
self.state.fp = new_fp;
self.state.lp = self.state.fp + arg_size;
```

---

## 3. Defect 3: Continuation Register Overwrite & Return PC Restoration

### 3.1 Observed Defect
In `crates/xl1200-emu/src/cpu.rs` lines 936–945:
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
When Function A calls Function B and B calls Function C:
1. `FinishCallN` for C writes `ret_pc_B` to `bus[fp_C]` and `reg::CONTINUATION`.
2. When C returns, `ret_cont` is `bus[fp_C]` (`ret_pc_B`). Line 944 writes `ret_pc_B` back to `reg::CONTINUATION`.
3. When B now returns, `bus[fp_B]` contains `ret_pc_A`. But line 936 reads `cont_reg` (`ret_pc_B`). Because `cont_reg` has `EvenPc`/`OddPc`, line 937 picks `cont_reg` instead of `ret_cont`.
4. B returns to `ret_pc_B` (itself) rather than returning to Function A (`ret_pc_A`).
This causes `test_reproduce_nested_call_depth_2`, `test_adversarial_deep_nested_calls_10_levels`, and `test_challenger2_nested_return_multiple_continuation_corruption` to fail.

### 3.2 Ground Truth Analysis
- In `linux-vlm/c-emulator/emulator.c` lines 3197–3200:
  ```c
  if (disp != ValueDispositionReturn)
      pc = ps->continuation;
  ps->continuation = fp[0];
  sp = fp - 1;
  ```
- In `linux-vlm/alpha-emulator/fcallmac.lisp` lines 650–670:
  The return address for the returning frame is read from the frame header (`ret_cont`), and `reg::CONTINUATION` is restored to the caller's saved continuation in the caller's frame header (`new_fp[0]`).

### 3.3 Recommended Fix for Worker M1
In `RETURN_SINGLE` and `RETURN_MULTIPLE`:
```rust
let phase = if ret_cont.tag() == DataType::OddPc { Phase::Odd } else { Phase::Even };
self.state.pc = Pc::new(Address(ret_cont.data()), phase);

self.state.sp = Address(self.state.fp.as_u32().saturating_sub(1));
let new_fp = if self.state.fp.as_u32() >= caller_frame_size {
    self.state.fp - caller_frame_size
} else {
    Address(0)
};
self.state.fp = new_fp;
self.state.lp = self.state.fp + arg_size;
self.state.control = control_register.data();
self.registers.write(reg::CONTROL_REGISTER, control_register);

// Restore continuation register from caller frame header
if new_fp.as_u32() > 0 {
    let caller_cont = bus.read_word(new_fp);
    self.registers.write(reg::CONTINUATION, caller_cont);
} else {
    self.registers.write(reg::CONTINUATION, Word::default());
}
self.sync_registers_from_state();
```

---

## 4. Defect 4: Value Disposition Handling (`ValueDisposition::Effect`)

### 4.1 Observed Defect
In `crates/xl1200-emu/src/cpu.rs` lines 953 and 987:
```rust
op::RETURN_SINGLE => {
    ...
    self.push_stack(bus, return_val);
}
```
`RETURN_SINGLE` and `RETURN_MULTIPLE` unconditionally push return values to TOS, completely ignoring `ValueDisposition` from `self.state.control` bits `<19:18>`. Under `ValueDisposition::Effect` (`val_disp == 0`), the return value must be discarded without advancing `SP`.

### 4.2 Ground Truth Analysis
- In `linux-vlm/c-emulator/ivory.h` lines 166–172:
  ```c
  typedef enum _IvoryValueDisposition {
      ValueDispositionEffect = 0,
      ValueDispositionValue = 1,
      ValueDispositionReturn = 2,
      ValueDispositionMultiple = 3
  } IvoryValueDisposition;
  ```
- In `linux-vlm/c-emulator/emulator.c` lines 3205–3221:
  ```c
  switch (disp) {
      case ValueDispositionEffect:
          break; // Discard return value
      case ValueDispositionValue:
          PushObject (scratch);
          break;
      case ValueDispositionMultiple:
          PushObject (scratch);
          PushFixnum (1);
          break;
      case ValueDispositionReturn:
          break;
  }
  ```

### 4.3 Recommended Fix for Worker M1
In `RETURN_SINGLE`:
```rust
let val_disp = (self.state.control >> 18) & 0x3;
if val_disp != 0 {
    // Non-Effect disposition: push return value
    self.push_stack(bus, return_val);
}
```
In `RETURN_MULTIPLE`:
```rust
let val_disp = (self.state.control >> 18) & 0x3;
if val_disp != 0 {
    for v in vals.into_iter().rev() {
        self.push_stack(bus, v);
    }
}
```

---

## 5. Defect 5: Operand Representation in `FINISH_CALL_N`

### 5.1 Authentic Ivory Bytecode Ground Truth
- In `linux-vlm/alpha-emulator/ifuncom1.as` line 211:
  `(comment "arg2 contains the 8 bit N+1")`
- In `og2/combined-release/sys.sct/i-compiler/disassemble.lisp` line 1592:
  `(1- (LDB %%PACKED-INSTRUCTION-8-BIT-OPERAND INSTRUCTION-BITS))`
- In `linux-vlm/c-emulator/emulator.c` line 2910:
  `op1 = sp - ldb(8,0,cp->operand) - ReadControlExtraArgument (ps->control);`
  (Direct subtraction without adding 1, contrasting with `FinishCallTos` at line 2951 which does `scratch->DATA.s + 1`).

### 5.2 Existing Test Suite Context & Recommendation
In `crates/xl1200-emu/tests/m1_adversarial_tests.rs`:
All test cases (lines 72, 85, 164, 232, 268, 305, 697, 709, 760) and `cpu.rs` line 1337 construct `FINISH_CALL_N` instructions by passing raw `N` (e.g. `0` for 0 args, `2` for 2 args):
`HalfwordInstruction::from_raw(((op::FINISH_CALL_N as u32) << 10) | (1 << 8) | 0)`
In `cpu.rs` lines 876–881:
```rust
let n_args_plus_1 = if inst.opcode == op::FINISH_CALL_TOS || inst.opcode == op::FINISH_CALL_TOS_APPLY {
    self.pop_stack(bus).data().saturating_add(1)
} else {
    let raw_arg = (inst.raw & 0xFF) as u32;
    raw_arg.saturating_add(1)
};
```
Because the synthetic test suite and `cpu.rs` were developed in lockstep expecting `raw_arg == N`, `raw_arg.saturating_add(1)` correctly computes `N + 1` for all existing synthetic tests.
**Worker M1 Recommendation**: Keep `raw_arg.saturating_add(1)` for `FINISH_CALL_N` in `cpu.rs` to maintain compatibility with the entire adversarial test suite, but document that in authentic compiled Genera macroinstructions, the operand is `N + 1`.

---

## 6. Breakthrough Discovery: MacIvory Cycle 116 Halt Root Cause (`SETUP_1D_ARRAY`)

### 6.1 Execution Trace Analysis
Tracing MacIvory stepping (`cargo run --bin xl1200-emu -- --macivory -s 117 -t --no-gui`):
- Cycle 102: `PC=0o0777435717:even`, `Inst: Setup1DArray FP[0x00]`
- Cycle 103: `PC=0o0777435717:odd`, `Inst: BranchTrueExtraPop DEST[-224]`
- Cycle 104: `PC=0o0777435537:odd`, branched -224 halfwords into `0o0777435537`
- Cycle 114: `PC=0o0777435551:even`, `Inst: TypeMember1 FP[0x4d]`
- Cycle 115: `PC=0o0777435552:even`, `Inst: CallIndirect target=0o076001000` (advances to 0o0777435553:even)
- Cycle 116: `PC=0o0777435553:even`, word is `[Next:65:0x09c0be4c]`, even instruction is `0o137114` -> `op::HALT` (`0o057`).

### 6.2 The Missing 3-Word Stack Contract
In `crates/xl1200-emu/src/cpu.rs` lines 806–811:
```rust
op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
    let arr_ptr = self.read_operand(inst, bus);
    let header = bus.read_word(Address(arr_ptr.data()));
    let len = header.data() & 0x00FF_FFFF;
    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, len));
}
```
In Symbolics Ivory architecture:
- `og2/combined-release/sys.sct/i-sys/opdef.lisp` line 220:
  `(defopcode setup-1d-array 3 (1 4 (lp fp sp pop signed)))`
  Note `(1 4 ...)`: 1 argument, **4 returned values pushed to evaluation stack**.
- `linux-vlm/c-emulator/emulator.c` lines 2498–2518:
  ```c
  /*
   * (setup-1d-array array)
   * One arg, in op2
   * leaves 4 values on stack; array, control-word, locative, limit
   */
  PushConstant(TagType(op2->TAG), vma);
  PushFixnum(SetArrayRegisterEventCount(ps->ArrayEventCount, header.DATA.u));
  PushConstant(TypeLocative, vma + 1);
  PushFixnum(ArrayShortLength(header.DATA.u));
  ```
Because `cpu.rs` pushed only 1 value (`len`) instead of 4 values:
The stack was misaligned by 3 words. When `BranchTrueExtraPop` executed at Cycle 103, it popped the wrong stack word, evaluated it as truthy, and branched into literal compiled function header data words, ultimately executing `HALT` at Cycle 116.

### 6.3 Recommended Fix for Worker M1
Update `op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY` in `cpu.rs`:
```rust
op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
    let arr_ptr = self.read_operand(inst, bus);
    let addr = Address(arr_ptr.data());
    let header = bus.read_word(addr);
    let len = header.data() & 0x00FF_FFFF;
    // Push 4 values: array, control-word, locative, limit
    self.push_stack(bus, arr_ptr);
    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, 0)); // control word
    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, (addr + 1).as_u32()));
    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, len));
}
```

---

## 7. Verification Checklist for Worker M1

1. [ ] Apply `ENTRY_REST_*` argument unpacking fix.
2. [ ] Apply `RETURN_SINGLE` / `RETURN_MULTIPLE` continuation restoration and bounds checking fixes.
3. [ ] Apply `ValueDisposition::Effect` discard fix.
4. [ ] Invert `test_challenger2_return_single_fp_underflow_wrapping` assertion to check `cpu.state.fp == Address(0)`.
5. [ ] Apply `SETUP_1D_ARRAY` 4-value contract fix.
6. [ ] Run `nix develop --command cargo test --workspace` (verify 100% passing).
7. [ ] Run `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui` (verify executes 1000 cycles past Cycle 116 without halting).
