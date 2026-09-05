# Comprehensive Survey Report: Ivory CPU Instruction Execution & Function Dispatch (R1)

**Agent**: Survey Explorer 1 (`teamwork_preview_explorer_survey_1`)  
**Mission Area**: R1 — CPU Instruction Execution & Function Dispatch  
**Workspace**: `/home/pl/projects/ivory`  
**Date**: 2026-09-05  

---

## Executive Summary

This survey provides an exhaustive architectural and forensic analysis of the Symbolics Ivory processor emulation pipeline within `crates/xl1200-emu`, evaluating the path required to execute instructions from the CPU reset vector (`0o777400100`) through the bootloader sequence into the Front End Processor (FEP) kernel (`IFEP-Kernel`).

Through execution traces of both standalone XL1200 boot PROMs (`fep330/rom.dump`) and MacIvory coprocessor images (`Device-PROM` and `IFEP-Kernel`), cross-referenced against OpenGenera 2.0 sources (`og2/combined-release/sys.sct/`), VLM sources (`linux-vlm/`), and MacIvory C substrate drivers (`docs/reference/macivory/substrate/`), we have uncovered five fundamental architectural divergences that currently halt execution and derail the CPU into invalid memory zones:

1. **Fatal Call Semantics Flaw (`START-CALL` vs Immediate Jump)**: Fullword call tags (`0o50..=0o57`) were treated by `cpu.rs` as direct branch jumps when `CdrCode::Jump` is present. In Ivory architecture, these opcodes are actually `START-CALL` instructions: they open a frame header and record the target in `CONTINUATION`, but execution *must continue sequentially in the caller* to push function arguments before `FINISH-CALL` transfers control.
2. **Stack Frame Header & Restoration Distortion**: `cpu.rs` pushed a 3-word frame (`ret_pc`, `old_fp`, `old_lp`) and assumed explicit pointers. True Ivory frame headers consist strictly of 2 words: `FP + 0` (`CONTINUATION` / return PC) and `FP + 1` (`Control Register`). The caller frame pointer is dynamically calculated as `FP - caller_frame_size` (bits `<16:9>` of CR), and `LP = FP + arg_size` (bits `<7:0>` of CR).
3. **Truthiness & NIL Evaluation Corruption**: `cpu.rs` treated `DataType::Null` (`0o00`) and any word with tag 0 as Lisp NIL. In Ivory Lisp semantics, only `DataType::Nil` (`0o24`) is false (`nil`). `DataType::Null` represents uninitialized storage. This caused conditional branches to misfire on uninitialized stack or memory slots.
4. **Branch Pop Invariant Inconsistencies**: The 16 branch opcodes follow strict stack-popping semantics governed by `popp`, `elsepopp`, and `extrapopp` flags in VLM / microcode. Several branch variants in `cpu.rs` popped incorrect stack counts.
5. **Reset Vector Resolution & MacIvory Boot Structure**: The 8-bit EPROM byte swap applied in `cpu.rs::reset_with_bus` is valid only for physical dual-EPROM dumps (`fep330/rom.dump`), but erroneously corrupted the entry point when running MacIvory `Device-PROM`.

---

## 1. CPU Instruction Fetch, Decoding & Execution Model

### 1.1 Instruction Encoding Formats

Symbolics Ivory is a tagged 40-bit architecture:
- Bits `<39:38>`: CDR Code (`Next=0`, `Nil=1`, `Normal=2`, `Jump=3`).
- Bits `<37:32>`: Data Type Tag (`0o00` to `0o77`).
- Bits `<31:0>`: Data Payload / Virtual Address.

Instruction fetch distinguishes two fundamentally distinct word types based on the tag:

```text
+---------------------+-------------------+---------------------------------------------+
| Tag Range           | Category          | Execution Behavior                          |
+---------------------+-------------------+---------------------------------------------+
| 0o60 ..= 0o77       | Packed Halfwords  | Two 18-bit instructions per 40-bit word.    |
|                     |                   | Even in <17:0>, Odd in <35:18>.             |
| 0o50 ..= 0o57       | Fullword Calls    | START-CALL instructions (see Section 2).    |
| 0o00 ..= 0o47       | Constant Literals | Full 40-bit word pushed directly to TOS;    |
|                     |                   | PC advances to next word (Phase::Even).     |
+---------------------+-------------------+---------------------------------------------+
```

### 1.2 The `CdrCode::Jump` Invariant

In packed instruction words (`tag >= 0o60`):
- When `cdr == CdrCode::Jump` (`3`): The word contains **only a single Even instruction**. The Odd halfword position is either unused or contains packed metadata.
- **Sequential Execution Rule**: When executing the Even instruction of a `CdrCode::Jump` word, sequential progression bypasses the Odd phase entirely and advances directly to `Address(PC.address + 1)`, `Phase::Even`.
- When `cdr != CdrCode::Jump`: Execution steps from `Phase::Even` to `Phase::Odd` at the same address, and only advances to `PC.address + 1`, `Phase::Even` after the Odd instruction executes.

### 1.3 Ground Truth: Fullword Call Tags Are NOT Jumps

In `crates/xl1200-emu/src/cpu.rs` (lines 248–296), the emulator currently executes:

```rust
// CURRENT FLAWED LOGIC IN cpu.rs
DataType::CallCompiledEven | DataType::CallCompiledEvenPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let target_addr = Self::resolve_target_address(word.data());
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::EvenPc, target_addr.0));
    if word.cdr() == CdrCode::Jump {
        self.state.pc = Pc::new(target_addr, Phase::Even);
    } else {
        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
    }
}
```

#### Why this breaks execution:
When `word.cdr() == CdrCode::Jump`, `cpu.rs` immediately jumps to `target_addr`!
However, in OpenGenera and VLM (`linux-vlm/alpha-emulator/fcallmac.lisp` lines 88–94, `og2/combined-release/sys.sct/i-compiler/disassemble.lisp.~60~` lines 2027–2050):
- Fullword call tags `0o50..=0o57` are **`START-CALL` operations**!
- Specifically:
  - `0o50` (`DTP-CALL-COMPILED-EVEN`): `START-CALL-COMPILED-EVEN`
  - `0o51` (`DTP-CALL-COMPILED-EVEN-PREFETCH`): `START-CALL-COMPILED-EVEN-PREFETCH`
  - `0o52` (`DTP-CALL-COMPILED-ODD`): `START-CALL-COMPILED-ODD`
  - `0o53` (`DTP-CALL-COMPILED-ODD-PREFETCH`): `START-CALL-COMPILED-ODD-PREFETCH`
  - `0o54` (`DTP-CALL-INDIRECT`): `START-CALL-INDIRECT`
  - `0o55` (`DTP-CALL-INDIRECT-PREFETCH`): `START-CALL-INDIRECT-PREFETCH`
  - `0o56` (`DTP-CALL-GENERIC`): `START-CALL-GENERIC`
  - `0o57` (`DTP-CALL-GENERIC-PREFETCH`): `START-CALL-GENERIC-PREFETCH`

#### The Correct Action:
1. `push-frame`: Push the current continuation (caller return PC) and control register to stack.
2. Store the target entry address into the CPU's `CONTINUATION` register (`set-continuation2r`).
3. **Always advance `PC` to `current_pc.address + 1`, `Phase::Even`!**
4. The caller now proceeds to evaluate argument forms (pushing them to the stack).
5. Only when the caller reaches `FinishCallN` (`0o134`), `FinishCallNApply` (`0o135`), `FinishCallTos` (`0o136`), or `FinishCallTosApply` (`0o137`) does the CPU jump to the callee target.

---

## 2. Stack Frame Architecture & Function Invocation Protocol

### 2.1 The Two-Word Frame Header

In contrast to conventional architectures that push dedicated frame pointers, Ivory employs an in-place stack model:

```text
Stack Offset | Contents
-------------|---------------------------------------------------------
FP + 0       | Saved Continuation (Caller Return PC, Tag EvenPc/OddPc, CDR 3)
FP + 1       | Saved Control Register (caller_frame_size, arg_size, etc.)
FP + 2       | Arg 0 (First supplied parameter)
FP + 3       | Arg 1
...          | ...
FP + (n+1)   | Arg n-1
LP + 0       | Local 0 (Initialized by entry instruction)
LP + 1       | Local 1
...          | Temporaries / Evaluation Stack
SP           | Top of Stack (TOS)
```

### 2.2 Control Register Packing Invariants

The Ivory `Control Register` (`CR`, register `0o0000`) encodes frame sizing and call control flags:
- Bits `<7:0>` (`cr.arg-size`): Number of arguments passed to this frame (`LP - FP`).
- Bit 8 (`cr.extra-argument`): Set if an implicit instance or extra argument was pushed.
- Bits `<16:9>` (`cr.caller-frame-size`): Difference between callee `FP` and caller `FP` (`new_FP - old_FP`).
- Bit 17 (`cr.apply`): 1 if call was dispatched via `Apply`.
- Bits `<19:18>` (`cr.value-disposition`): Return value destination (`0=Effect`, `1=Value`, `2=Return`, `3=Multiple`).
- Bit 22 (`cr.call-started`): Flag indicating an open uncompleted `StartCall` frame.
- Bit 27 (`cr.trace-pending`): Instruction tracing active.

### 2.3 `FinishCall` Invocation Mechanics

Derived from `linux-vlm/alpha-emulator/fcallmac.lisp` (lines 200–252):
```text
1. new_LP = (apply ? SP : SP + 1)
2. new_FP = SP - nargs - (extra_arg ? 1 : 0)
3. arg_size = new_LP - new_FP
4. caller_frame_size = new_FP - old_FP
5. Assemble callee Control Register:
     CR<7:0>   = arg_size
     CR<8>     = extra_arg
     CR<16:9>  = caller_frame_size
     CR<17>    = apply
     CR<19:18> = value_disposition
6. Callee Target = CONTINUATION register
7. Return Address = caller's NextPC
8. CONTINUATION = Return Address
9. PC = Callee Target
10. FP = new_FP, LP = new_LP
```

### 2.4 Function Return Mechanics (`ReturnSingle` / `ReturnMultiple`)

Derived from `linux-vlm/alpha-emulator/fcallmac.lisp` (`abandon-frame-simple`, lines 650–696):
```text
1. Save return value(s) from TOS.
2. Read saved_continuation from bus.read_word(FP + 0).
3. Read saved_control from bus.read_word(FP + 1).
4. Extract caller_frame_size = (current_CR >> 9) & 0xFF.
5. Restore SP = FP - 1.
6. Restore FP = FP - caller_frame_size.
7. Restore Control Register = saved_control.
8. Restore LP = FP + (saved_control & 0xFF).
9. Restore PC = current CONTINUATION register (installed at finish-call).
10. Restore CONTINUATION = saved_continuation.
11. Push return value(s) to stack according to caller's value disposition.
```

---

## 3. Branch Mechanics & Truthiness Evaluation

### 3.1 The Lisp NIL Invariant

In `crates/xl1200-emu/src/cpu.rs` (lines 123–125):
```rust
pub fn is_nil(word: Word) -> bool {
    word.tag() == DataType::Nil || word.tag() == DataType::Null || word.tag_bits() == 0
}
```
This definition is severely flawed.
- In Symbolics Ivory architecture (`linux-vlm/alpha-emulator/imacloop.lisp` line 25):
  `(TagType t1 t1) (SUBQ t1 |TypeNIL| t1 "Compare to NIL")`
- **Only `DataType::Nil` (`0o24`) is Lisp NIL (false).**
- `DataType::Null` (`0o00`) is uninitialized memory / null storage, NOT boolean false!
- Numeric 0 (`Fixnum 0`), empty locatives, and uninitialized words are truthy in Lisp.
- Treating `DataType::Null` as NIL causes conditional jumps to take erroneously when encountering uninitialized stack slots.

### 3.2 Complete Branch Opcode Specification

Ivory provides 16 conditional branch instructions generated by macro `ibranchcond (invertp popp elsepopp extrapopp)`:
- `popbr = (popp ? 1 : 0) + (extrapopp ? 1 : 0)` (number of words popped if branch taken)
- `popnbr = (elsepopp ? 1 : 0) + (extrapopp ? 1 : 0)` (number of words popped if branch NOT taken)

```text
+--------+---------------------------------------+---------+------+----------+-----------+-------+--------+
| Opcode | Mnemonic                              | Invert? | popp | elsepopp | extrapopp | popbr | popnbr |
+--------+---------------------------------------+---------+------+----------+-----------+-------+--------+
| 0o060  | BranchTrue                            | No      | Yes  | Yes      | No        | 1     | 1      |
| 0o061  | BranchTrueElseExtraPop                | No      | No   | Yes      | Yes       | 1     | 2      |
| 0o062  | BranchTrueAndExtraPop                 | No      | Yes  | No       | Yes       | 2     | 1      |
| 0o063  | BranchTrueExtraPop                    | No      | Yes  | Yes      | Yes       | 2     | 2      |
| 0o064  | BranchTrueNoPop                       | No      | No   | No       | No        | 0     | 0      |
| 0o065  | BranchTrueAndNoPop                    | No      | No   | Yes      | No        | 0     | 1      |
| 0o066  | BranchTrueElseNoPop                   | No      | Yes  | No       | No        | 1     | 0      |
| 0o067  | BranchTrueAndNoPopElseNoPopExtraPop   | No      | No   | No       | Yes       | 1     | 1      |
| 0o070  | BranchFalse                           | Yes     | Yes  | Yes      | No        | 1     | 1      |
| 0o071  | BranchFalseElseExtraPop               | Yes     | No   | Yes      | Yes       | 1     | 2      |
| 0o072  | BranchFalseAndExtraPop                | Yes     | Yes  | No       | Yes       | 2     | 1      |
| 0o073  | BranchFalseExtraPop                   | Yes     | Yes  | Yes      | Yes       | 2     | 2      |
| 0o074  | BranchFalseNoPop                      | Yes     | No   | No       | No        | 0     | 0      |
| 0o075  | BranchFalseAndNoPop                   | Yes     | No   | Yes      | No        | 0     | 1      |
| 0o076  | BranchFalseElseNoPop                  | Yes     | Yes  | No       | No        | 1     | 0      |
| 0o077  | BranchFalseAndNoPopElseNoPopExtraPop  | Yes     | No   | No       | Yes       | 1     | 1      |
+--------+---------------------------------------+---------+------+----------+-----------+-------+--------+
```

---

## 4. Extended Macroinstructions Evaluation

### 4.1 `LDB` & `CHAR_LDB` (Opcodes `0o170`, `0o171`)
- **Encoding**: 10-bit operand contains:
  - Bits `<4:0>`: Rotation count `ROTATION = (32 - position) & 0x1F`.
  - Bits `<9:5>`: Size minus 1 (`size - 1`).
- **Operation**: Pops 1 argument from TOS.
  ```rust
  let rotation = (inst.raw & 0x1F) as u32;
  let size = (((inst.raw >> 5) & 0x1F) as u32) + 1;
  let mask = if size >= 32 { 0xFFFF_FFFF } else { (1u32 << size) - 1 };
  let result = val.rotate_left(rotation) & mask;
  ```
  *(Verified: `xl1200-emu` implementation correctly implements this hardware rotation formula).*

### 4.2 `DPB` & `CHAR_DPB` (Opcodes `0o370`, `0o371`)
- **Encoding**:
  - Bits `<4:0>`: Bit position within word.
  - Bits `<9:5>`: Size minus 1.
- **Stack Contract**:
  - TOS (`SP`): `integer` target word.
  - `SP - 1`: `newbyte` word.
- **Operation**:
  ```rust
  let integer = self.pop_stack(bus);
  let newbyte = self.pop_stack(bus);
  let mask = if size >= 32 { 0xFFFF_FFFF } else { (1u32 << size) - 1 };
  let inplace_mask = mask << position;
  let result = (integer.data() & !inplace_mask) | ((newbyte.data() & mask) << position);
  self.push_stack(bus, Word::new(CdrCode::Next, tag, result));
  ```
  *(Verified: `xl1200-emu` correctly pops `integer` then `newbyte` and computes the deposit).*

### 4.3 `CoprocessorRead` & `CoprocessorWrite` (Opcodes `0o156`, `0o157`)
- **`CoprocessorRead` (10-bit immediate operand)**:
  - Register `0o1002` (`514`, `CoprocessorRegisterMicrosecondClock`): Returns elapsed system microseconds as `DataType::Fixnum`.
  - Registers `0o1003..=0o1007`: Virtual memory coprocessor registers (`VMRegisterCommand`, `VMRegisterAddress`, `VMRegisterExtent`).
- **`CoprocessorWrite` (10-bit immediate operand, pops 1 word)**:
  - Register `0o1010` (`520`): MacIvory host life-support interrupt trigger. Sets bit 0 (`GUEST_TO_HOST_SIGNALS`) in `embCommunicationArea`.

---

## 5. Coprocessor Boot Structure & Reset Vector Analysis

### 5.1 Standalone XL1200 vs MacIvory Memory Mapping

```text
+-------------------+----------------------------+---------------------------------------------+
| Feature           | Standalone XL1200          | MacIvory Coprocessor (NuBus)                |
+-------------------+----------------------------+---------------------------------------------+
| Boot Media        | Physical EPROMs            | Host RAM preload + Life Support Channels    |
| ROM Mapping       | 0o777400000 - 0o777577777  | Device-PROM (17,120 words) at 0o777400000   |
| Kernel Mapping    | In ROM / Disk load         | IFEP-Kernel overlay (49,019 words) in RAM   |
| Reset Vector      | 0o777400100 -> 0o0777425542| ivBR Pseudo BootROM / IFEP listener entry   |
| Hardware Paging   | 256 words/page (Rev 0-4)   | 256 words/page                              |
| Comm Area         | Physical 0o001011000       | Physical 0o001011000 (embCommunicationArea) |
+-------------------+----------------------------+---------------------------------------------+
```

### 5.2 Forensic Diagnosis of Current Emulator Trace Divergence

1. **MacIvory Mode Run (`--macivory -s 500 -t --no-gui`)**:
   - `cpu.rs` applied dual-EPROM byte swapping to `0xd13b`, obtaining `0x3bd1` (`0o0777435721`).
   - This address is inside `SCSI-TAPE` methods in `Device-PROM`.
   - The first fullword call instruction (`0o54` / `CallIndirect`) was executed as a branch jump directly into constant pools.
2. **XL1200 Mode Run (`-r ivory-fep-roms/fep330/rom.dump -s 50 -t --no-gui`)**:
   - Correctly entered FEP 3.30 boot function at `0o0777425542`.
   - Executed valid instructions sequentially through cycle 17.
   - At cycle 18 (`PC=0o0777425221`), encountered `[Jump:56:0x00f80307]` (`CallGeneric`). Because of the `CdrCode::Jump` branch bug, the CPU jumped directly to `0o0777401407` instead of executing the caller's argument pushes.
   - At cycle 45, encountered `CallIndirect` targeting `0o076000003`, jumping directly into the ROM header table of constants, corrupting all register state.

---

## 6. Implementation Gap Analysis Matrix

| Subsystem / Feature | Current `xl1200-emu` Status | Ground Truth Specification | Impact / Severity |
|---|---|---|---|
| **Fullword Calls (`0o50..=0o57`)** | Erroneously branches when `cdr == Jump` | Must act as `START-CALL`: push frame, set `CONTINUATION`, sequence to `PC + 1` | **P0 (Critical Blocker)** |
| **Stack Frame Header** | Pushes 3 words (`ret_pc`, `old_fp`, `old_lp`) | Strictly 2 words: `Continuation` (`FP+0`) and `Control Register` (`FP+1`) | **P0 (Critical Blocker)** |
| **Call Sizing (`FinishCall`)** | Sets `fp = sp - nargs`, ignores CR packing | Packs `arg_size` (`<7:0>`) and `caller_frame_size` (`<16:9>`) into CR | **P0 (Critical Blocker)** |
| **Frame Unwind (`ReturnSingle/Multiple`)** | Reads `old_fp` from `FP + 1` | Restores `FP = FP - (CR >> 9) & 0xFF`, `LP = FP + (CR & 0xFF)`, `SP = FP - 1` | **P0 (Critical Blocker)** |
| **Lisp NIL Definition (`is_nil`)** | Treats `Null` (`0o00`) and tag 0 as NIL | Strictly `DataType::Nil` (`0o24`). `Null` is uninitialized storage | **P1 (High)** |
| **Branch Pop Logic** | Handful of hardcoded approximations | 16 discrete states matching `ibranchcond (invert popp elsepopp extrapopp)` | **P1 (High)** |
| **Reset Vector Decode** | Blindly byte-swaps lower 16 bits | Byte-swap only for physical dual-EPROMs; direct entry for MacIvory images | **P1 (High)** |
| **LDB / DPB Instructions** | Implemented and verified against tests | Matches hardware rotation and deposit specification | **Completed / Verified** |
| **Coprocessor Read / Write** | Clock (`0o1002`) & LifeSupport Interrupt (`0o1010`) | Matches MacIvory coprocessor register protocol | **Completed / Verified** |

---

## 7. Recommended Implementation Roadmap for R1

1. **Phase 1: Function Call Protocol Overhaul (`crates/xl1200-emu/src/cpu.rs`)**:
   - Refactor `step()` for `DataType::CallCompiledEven..=GenericPrefetch` to perform standard `START-CALL` semantics (push 2-word frame, save target to `CONTINUATION`, advance `PC` sequentially to `PC.address + 1`, `Phase::Even`).
   - Implement authentic 2-word stack frame header (`FP + 0 = Continuation`, `FP + 1 = Control Register`).
   - Implement `FinishCall` logic: assemble `arg_size` and `caller_frame_size` into `Control Register`, swap `PC` to callee target and `CONTINUATION` to return address.
   - Implement authentic `ReturnSingle` and `ReturnMultiple`: restore `FP` via caller frame size displacement and `LP` via caller arg size.
2. **Phase 2: Branch & Truthiness Corrections**:
   - Correct `is_nil` to match `word.tag() == DataType::Nil`.
   - Implement exact 16-branch pop count dispatch table according to Section 3.2.
3. **Phase 3: Reset Vector & MacIvory Bootloader Dispatch**:
   - Differentiate reset vector handling: physical EPROM swap for XL1200 standalone (`fep330/rom.dump`) vs native entry point for MacIvory `Device-PROM` / `IFEP-Kernel`.
4. **Phase 4: Regression Testing & End-to-End Tracing**:
   - Add unit tests for 2-word frame push, `FinishCall`, and `ReturnSingle`.
   - Run batch stepping through `fep330/rom.dump` past cycle 50 and verify that execution reaches the FEP initialization loops.
