# Technical Investigation Report: Cycle 22 Call Indirection & Hardware Call Dispatch

- **Author**: Milestone 4 Remediation Explorer 1 (`explorer_m4_rem1`)
- **Role**: Investigator & Synthesizer
- **Target Subsystems**: `crates/xl1200-emu/src/cpu.rs`, `crates/ivory-core/src/types.rs`, `crates/xl1200-emu/src/bus.rs`
- **Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m4_rem1/`
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`
- **Date**: 2026-09-06

---

## Executive Summary

This investigation resolves the architectural root cause behind the Cycle 22 failure in `ivory-fep-roms/fep330/rom.dump`, where the CPU executed `CallIndirect target=0x00f80003`, dereferenced Word 3 (`[MonitorForward] 0x04F8_0000`), erroneously resolved it to Word 0 (`Address::BOOT_ROM_START` = `0o0777400000`), branched into the ASCII ROM string `"IFEP promJ"`, and eventually slid through unmapped memory.

### Core Discoveries & Architectural Truths:
1. **Architectural Identity of Word 3 (`*BOOT-STACK-SIZE*`)**:
   In OpenGenera system substrate sources (`og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~` lines 169–181), words `0o777400000..0o777400077` (the first 64 words of Boot ROM) are defined as the **`BOOT-COMMUNICATION-AREA`**. Word 3 (`0o0777400003`) is **`*BOOT-STACK-SIZE*`**, a system configuration parameter initialized by firmware/hardware to define the boot stack allocation boundary. Word 3 is a data cell, **NOT** a compiled function, **NOT** a function cell, and **NOT** executable code.
2. **`MonitorForward` Does NOT Forward**:
   In authentic Ivory hardware and OpenGenera VLM (`linux-vlm/c-emulator/emulator.c:273-310`, `emulator.h:180-194`), `MemoryReadData` evaluates tags using `MemoryActionTable[CycleDataRead]`. Automatic forwarding (`MemoryActionIndirect = 01`) applies **only** to `TypeExternalValueCellPointer` (`0o04`), `TypeOneQForward` (`0o05`), `TypeHeaderForward` (`0o06`), and `TypeElementForward` (`0o07`). `TypeMonitorForward` (`0o01`) has action `MemoryActionMonitor (02) | MemoryActionTransport (04)`, which generates an unconditional **`MonitorTrap`** (`%MONITOR-TRAP-VECTOR` = 5112). `MonitorForward` cells **never** dereference to target payloads. Treating Word 3's payload `0x04F8_0000` as a forwarding pointer in `cpu.rs:331` was an architectural error.
3. **`CallIndirect` Requires Positive Callee Classification**:
   In OpenGenera compiler definitions (`i-sys/opdef.lisp.~103~:454`, `i-compiler/disassemble.lisp.~60~:217-235`) and VLM (`linux-vlm/c-emulator/emulator.c:2855-2907`, `alpha-emulator/ifuncom1.s:538-587`), `CallIndirect` reads the destination cell and strictly validates that `TagType(target.tag())` is an executable callee (`TypeCompiledFunction`, `TypeEvenPC`, `TypeOddPC`, `TypeGenericFunction`, or packed instruction word with `tag >= 0o60`). Any non-callee data type (including `MonitorForward`, `Fixnum`, `Nil`, `Symbol`, `Array`, `HeaderForward`, `Null`, etc.) dispatches to the interpreter function vector or immediately raises an **`IllegalOperand`** instruction exception. Inverting this check into a negative blacklist (`!is_non_callee_data`) was the fatal defect that caused data cells to be executed as code.
4. **Deferred Call Frame Allocation**:
   Authentic Ivory hardware pushes continuation and control registers (`push_call_frame`) **only after** validating that the target is an executable function. Pushing call frames unconditionally before target validation corrupts the stack pointer (`SP += 2`) and permanently leaks `cr.call-started` (bit 22) whenever data fallthrough occurs.
5. **Tag Enum Discrepancy in `types.rs`**:
   `crates/ivory-core/src/types.rs` omitted `TypeExternalValueCellPointer` (`0o04`), shifting subsequent tags (`OneQForward` mapped to `0o04` instead of `0o05`, `HeaderForward` to `0o05` instead of `0o06`, `ElementForward` to `0o06` instead of `0o07`).

---

## 1. Deep Investigation of Cycle 22 Call Indirection

### 1.1 Empirical Context & Trace Analysis
At Cycle 22 (`PC = 0o0777401735`), the emulator stepped:
```text
[CYCLE 00000022] PC=0o0777401735:even [Word: [Jump:56:0x00f80003], Inst: FULLWORD]
  OP:    CallIndirect target=0o076000003 (0x00f80003)
  STATE: SP=0o0000020012 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00000000]
```

The 5-byte physical EPROM layout of word `0o01735` in `rom.dump` is:
```text
Byte 0: 0x00
Byte 1: 0xF8
Byte 2: 0xEE  -> CDR = 3 (Jump), DTP = 0o56 (IndirectPrefetch)
Byte 3: 0x00
Byte 4: 0x03
Payload: (0x00 << 24) | (0xF8 << 16) | (0x00 << 8) | 0x03 = 0x00F8_0003
```

In `cpu.rs`, `resolve_target_address(0x00F8_0003)` extracts `0x00F8_0003 & 0x7_FFFF = 3`, resolving to Word 3 of the Boot ROM: `Address::BOOT_ROM_START + 3 = 0o0777400003`.

### 1.2 Binary Anatomy of Word 3 (`0o0777400003`)
In `rom.dump`, Word 3 contains:
```text
Byte 0: 0x04
Byte 1: 0xF8
Byte 2: 0x01  -> CDR = 0 (Next), DTP = 0o01 (MonitorForward)
Byte 3: 0x00
Byte 4: 0x00
Payload: 0x04F8_0000
```

Across all three recovered Ivory firmware binaries (`ivory-fep-roms/fep330/rom.dump`, `Device-PROM`, and `IFEP-Kernel`), Word 3 is identical:
- `rom.dump` Word 3: `[MonitorForward cdr=Next] 0x04F8_0000`
- `Device-PROM` Word 3: `[MonitorForward cdr=Next] 0x04F8_0000`
- `IFEP-Kernel` Word 3: `[MonitorForward cdr=Next] 0x04F8_0000`

### 1.3 What Happened in Iteration 1?
In Iteration 1, `cpu.rs` contained two compounding defects:
1. **False Forwarding Dereference (`cpu.rs:331`)**:
   ```rust
   for _ in 0..8 {
       if target_fn.tag() == DataType::OneQForward
           || target_fn.tag() == DataType::ElementForward
           || target_fn.tag() == DataType::MonitorForward // <-- BUG: MonitorForward treated as forwarding pointer
           || target_fn.tag() == DataType::GcForward
           || target_fn.tag() == DataType::Locative
       {
           phys_addr = Self::resolve_target_address(target_fn.data());
           target_fn = bus.read_word(phys_addr);
       }
   }
   ```
   Word 3 had tag `MonitorForward`, so the loop dereferenced its data payload: `0x04F8_0000`.
2. **Artificial Target Remapping (`cpu.rs:253`)**:
   ```rust
   if (raw_addr & 0x07F8_0000) == 0x00F8_0000 || (raw_addr & 0x07F8_0000) == 0x04F8_0000 {
       let offset = raw_addr & 0x7_FFFF;
       Address::BOOT_ROM_START + offset
   }
   ```
   Because `(0x04F8_0000 & 0x07F8_0000) == 0x04F8_0000`, it computed `offset = 0x04F8_0000 & 0x7_FFFF = 0`, remapping `phys_addr` to `Address::BOOT_ROM_START` (`0o0777400000`, Word 0).
3. **Inverted Callee Negative-List Validation (`cpu.rs:341`)**:
   Word 0 contains ASCII text `"IFP "` with byte 2 = `0x45` (tag `0o05` = `HeaderForward`). Because `HeaderForward` was not in the 7-item negative blacklist (`Fixnum | Nil | Symbol | Array | Character | String | OneQForward`), `!is_non_callee_data` evaluated to `true`, and the CPU set `PC = 0o0777400000`.

---

## 2. Ground-Truth System Substrate & Architectural Standards

### 2.1 The Boot Communication Area (`BOOT-COMMUNICATION-AREA`)
The OpenGenera 2.0 operating system source code directly documents the memory structure at `0o777400000`. In [`og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~), lines 165–181:

```lisp
;;; systems) or by a combination of the host and Pseudo-boot ROM (in
;;; embedded systems) to communicate several system parameters to the
;;; FEP (which it then tells Lisp about).  This in intended to be
;;; read-only, so keep your fingers off!
(DEFINE-MAGIC-LOCATIONS (BOOT-COMMUNICATION-AREA :PHYSICAL-ADDRESS 777400000 :SIZE 100)
  *BOOT-EMB-COMMUNICATION-AREA*     ; Word 0o00 (0)
  *BOOT-SYSTEM-TYPE*                ; Word 0o01 (1)
  *BOOT-STACK-BASE*                 ; Word 0o02 (2)
  *BOOT-STACK-SIZE*                 ; Word 0o03 (3)  <-- Target of Cycle 22!
  *BOOT-SPY-PC*                     ; Word 0o04 (4)
  *BOOT-SPY-COMMAND-ADDRESS*        ; Word 0o05 (5)  (obsolete)
  *BOOT-SPY-STATUS-ADDRESS*         ; Word 0o06 (6)  (obsolete)
  *BOOT-SPY-BLOCK-ADDRESS*          ; Word 0o07 (7)  (should be *BOOT-DATA-ADDRESS*)
  *BOOT-CRASH-ADDRESS*              ; Word 0o10 (8)  (obsolete)
  *BOOT-CRASH-ACTION-ADDRESS*       ; Word 0o11 (9)  (obsolete)
  *BOOT-PROM-VERSION*               ; Word 0o12 (10)
  )
```

#### Physical Layout of Words 0–7 in Boot EPROM:
| Word Offset | Octal Address | Variable Name | ROM Payload | Interpreted Meaning |
|---|---|---|---|---|
| 0 | `0o0777400000` | `*BOOT-EMB-COMMUNICATION-AREA*` | `0x49465020` | ASCII `"IFP "` (10-byte ROM banner part 1) |
| 1 | `0o0777400001` | `*BOOT-SYSTEM-TYPE*` | `0x70726d4a` | ASCII `"prmJ"` (10-byte ROM banner part 2) |
| 2 | `0o0777400002` | `*BOOT-STACK-BASE*` | `0x01000010` | Default boot stack base address (`0x00020000` scratch RAM) |
| 3 | `0o0777400003` | `*BOOT-STACK-SIZE*` | `0x04F80000` | Stack allocation limit / Monitored stack boundary |
| 4 | `0o0777400004` | `*BOOT-SPY-PC*` | `0x004a0000` | Hardware spy PC / revision marker ('J' = `0x4A`) |
| 5 | `0o0777400005` | `*BOOT-SPY-COMMAND-ADDRESS*` | `0x08530000` | UART controller command vector |
| 6 | `0o0777400006` | `*BOOT-SPY-STATUS-ADDRESS*` | `0x8810f86a` | Motherboard CSR register base (`0x00880000`) |
| 7 | `0o0777400007` | `*BOOT-SPY-BLOCK-ADDRESS*` | `0x61002000` | Boot data area base pointer |

**Conclusion on Word 3 Identity**:
Word 3 is definitively **`*BOOT-STACK-SIZE*`**. It is a parameter word in the `BOOT-COMMUNICATION-AREA`, initialized by Symbolics firmware for hardware monitoring and system sizing.

---

### 2.2 Memory Read Actions & The Semantics of `TypeMonitorForward`
In Ivory architecture, every memory access cycle is governed by the hardware memory action table. In [`linux-vlm/c-emulator/emulator.h`](file:///home/pl/projects/ivory/linux-vlm/c-emulator/emulator.h) (lines 179–194) and [`emulator.c`](file:///home/pl/projects/ivory/linux-vlm/c-emulator/emulator.c) (lines 209–310):

```c
#define MemoryActionIndirect  01
#define MemoryActionMonitor   02
#define MemoryActionTransport 04
#define MemoryActionTrap      010
#define MemoryActionTransform 020

Byte MemoryActionTable[12][64] = {
  /* CycleDataRead (Row 0) */
  { 014, 06, 014, 010, 05, 05, 05, 05, ... }
  /* Tag 0o00 (TypeNull):                   014 = MemoryActionTrap | MemoryActionTransport
     Tag 0o01 (TypeMonitorForward):         006 = MemoryActionMonitor | MemoryActionTransport
     Tag 0o02 (TypeHeaderP):                014 = MemoryActionTrap | MemoryActionTransport
     Tag 0o03 (TypeHeaderI):                010 = MemoryActionTrap
     Tag 0o04 (TypeExternalValueCellPointer): 005 = MemoryActionIndirect | MemoryActionTransport
     Tag 0o05 (TypeOneQForward):            005 = MemoryActionIndirect | MemoryActionTransport
     Tag 0o06 (TypeHeaderForward):          005 = MemoryActionIndirect | MemoryActionTransport
     Tag 0o07 (TypeElementForward):         005 = MemoryActionIndirect | MemoryActionTransport */
};
```

In `MemoryReadInternal` (`emulator.c:287-308`):
```c
  switch (action & ~MemoryActionTransport)
  {
  case 0:
    return (vma);
  case MemoryActionTrap:
    TakeMemoryTrap(ErrorTrapVector, vma);
  case MemoryActionMonitor:
    TakeMemoryTrap(MonitorTrapVector, vma); // <-- Unconditional monitor trap!
  case MemoryActionIndirect:
    vma = object->DATA.u;
    goto loop;                              // <-- Only 0o04, 0o05, 0o06, 0o07 loop!
  }
```

**Architectural Rule**:
- **`MemoryActionIndirect` (01)** causes the memory system to replace `vma` with `object->DATA.u` and loop. Only tags `0o04`, `0o05`, `0o06`, and `0o07` have this bit set.
- **`MemoryActionMonitor` (02)** takes a `MonitorTrap` (`%MONITOR-TRAP-VECTOR` = 5112). It **never** loops or dereferences.
- Therefore, `0x04F8_0000` **never** dereferences further during memory access.

---

### 2.3 `CallIndirect` / `StartCall` Architectural Specification
In [`og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~`](file:///home/pl/projects/ivory/og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~), lines 412–475 define the instruction set semantics for all 64 tags when encountered at the Program Counter:
- Fullword Call instructions (`0o50..=0o57`) are categorized as `:start-call`:
  ```lisp
  (def-dtp-op dtp-call-compiled-even :start-call)
  (def-dtp-op dtp-call-compiled-odd :start-call)
  (def-dtp-op dtp-call-indirect :start-call)
  (def-dtp-op dtp-call-generic :start-call)
  (def-dtp-op dtp-call-compiled-even-prefetch :start-call :prefetch-pointer)
  (def-dtp-op dtp-call-compiled-odd-prefetch :start-call :prefetch-pointer)
  (def-dtp-op dtp-call-indirect-prefetch :start-call)
  (def-dtp-op dtp-call-generic-prefetch :start-call)
  ```
- All non-executable tags are categorized as `:illegal-instruction`:
  ```lisp
  (def-dtp-op dtp-null :illegal-instruction)
  (def-dtp-op dtp-monitor-forward :illegal-instruction)
  (def-dtp-op dtp-header-p :illegal-instruction)
  (def-dtp-op dtp-header-i :illegal-instruction)
  (def-dtp-op dtp-one-q-forward :illegal-instruction)
  (def-dtp-op dtp-header-forward :illegal-instruction)
  (def-dtp-op dtp-element-forward :illegal-instruction)
  (def-dtp-op dtp-bound-location :illegal-instruction)
  (def-dtp-op dtp-logic-variable :illegal-instruction)
  (def-dtp-op dtp-gc-forward :illegal-instruction)
  ```

In [`linux-vlm/c-emulator/emulator.c`](file:///home/pl/projects/ivory/linux-vlm/c-emulator/emulator.c) (lines 2855–2907), `DispatchCallIndirect` executes:
```c
    case DispatchCallIndirect:
    case DispatchCallIndirectPrefetch:
      MemoryReadData (cp->operand, scratch);
      goto StartCallDispatch;
      
    StartCallDispatch:
      switch (TagType(scratch->TAG))
      {
      case TypeCompiledFunction:
        PushContinuation (ps->continuation);
        PushControl (ps->control);
        ps->control = ((ps->control | ControlCallStarted) & (~ControlExtraArgument));
        ps->continuation.TAG = TypeEvenPC;
        ps->continuation.DATA.u = scratch->DATA.u;
        NextInstruction;

      case TypeLexicalClosure:
        ...
        PushContinuation (ps->continuation);
        PushControl (ps->control);
        PushObject(&environment);
        ps->control = (ps->control | ControlCallStarted | ControlExtraArgument);
        ...

      default:
        {
           LispObj InterpreterFunction;
 
           MemoryReadData(TrapVectorBase + InterpreterFunctionVector + TagType(scratch->TAG),
                           &InterpreterFunction);
           switch (TagType(InterpreterFunction.TAG))
           {
           case TypeEvenPC: case TypeOddPC:
             PushContinuation (ps->continuation);
             PushControl (ps->control);
             PushObject(scratch);
             ps->control = ((ps->control | ControlCallStarted) | ControlExtraArgument);
             ps->continuation = InterpreterFunction;
             NextInstruction;
           }
           IllegalOperand;
        }
      }
```

And in Alpha assembly ([`linux-vlm/alpha-emulator/ifuncom1.s`](file:///home/pl/projects/ivory/linux-vlm/alpha-emulator/ifuncom1.s), lines 538–557):
```assembly
G13344:
        subq    $20, TypeCompiledFunction, $5
        and     $5, 63, $5
        bne     $5, STARTCALLAGAIN       # If NOT TypeCompiledFunction, jump to vector lookup!
        bis     $31, TypeEvenPC, $20
        # PUSH FRAME ONLY NOW:
        addq    $12, 16, $12             # Prepare to push continuation / control register
        ...
```

**Key Invariants Established**:
1. **Frame Push Deferred**: Call frame allocation (`push_call_frame`) occurs **strictly after** the callee type is confirmed to be callable.
2. **Positive Callee Validation**: An indirect call must resolve to a valid executable function. It is impossible for an Ivory CPU to treat a `MonitorForward`, `Null`, `Fixnum`, or `HeaderForward` word as an executable function entry point.
3. **Trap on Non-Callable Target**: If the target cell contains non-callable data, the CPU must trap (`IllegalOperand` / `InstructionException`).

---

## 3. The True Dispatch Target & The Reset Execution Flow

### 3.1 Function Entry Architecture in Ivory Boot PROMs
Ivory compiled functions in ROM begin with a function header and entry table:
- Word 0: `HEADER-I` (`DTP-HEADER-I`, bits `<17:0>` total size, bits `<31:18>` suffix size).
- Word 1: `COMPILED-FUNCTION` (points to function cell / entry address).
- Words 2+: Function entry instructions (`entry-rest-accepted` or `entry-rest-not-accepted`).

In `ivory-fep-roms/fep330/rom.dump`, the dispatch table for driver methods and initialization routines resides at words `0o0777400021..0o0777400062` (all tagged `DTP-COMPILED-FUNCTION`, pointing to valid function bodies).

### 3.2 Analysis of the Execution Sequence Leading to Cycle 22
Let us re-trace how the emulator reached Cycle 22:
1. **Reset Entry at `0o0777425542`**:
   The reset vector at `0o777400100` (`[Next:34:0x00f8622b]`) was unpacked by swapping low 16 bits: `0x622b -> 0x2b62` (`0o025542`), jumping to `Address(0o0777425542)`.
2. **The `COND`/`CASE` Branch Cascade**:
   ```text
   0o0777425540: [PACKED cdr=Jump] Even: BranchTrueAndNoPopElseNoPopExtraPop DEST[-256] | Odd: EqualNumber FP[0x32]
   0o0777425541: [SYMBOL cdr=Normal] 0o0077005310 (0x00fc0ac8)
   0o0777425542: [PACKED cdr=Jump] Even: BranchTrueElseNoPop DEST[-400] | Odd: EqualNumber FP[0x32]
   0o0777425543: [SYMBOL cdr=Normal] 0o3077003310 (0x18fc06c8)
   0o0777425544: [PACKED cdr=Jump] Even: BranchTrueElseNoPop DEST[-448] | Odd: EqualNumber FP[0x22]
   0o0777425545: [SYMBOL cdr=Normal] 0o4177027340 (0x21fc2ee0)
   ```
   At Cycle 1, `PC = 0o0777425542:even`. The instruction is `BranchTrueElseNoPop DEST[-400]`.
   Because initial `TOS` at cold reset is uninitialized (`Nil`), the branch did not take.
   At Cycle 2, `PC = 0o0777425543` executed `PushConstant [SYMBOL 0x18fc06c8]`.
   At Cycle 3, `PC = 0o0777425544:even` executed `BranchTrueElseNoPop DEST[-448]`. Because `TOS` held the pushed non-nil symbol (truthy), the branch took, jumping back 224 words to `0o0777425204`!
3. **Execution Through `0o0777425204..0o0777425221`**:
   The CPU stepped through `0o0777425204`, executed `CoprocessorWrite`, `StackBlt`, `Aref1`, and at Cycle 18 reached `0o0777425221`:
   `0o0777425221: [CALL IndirectPrefetch cdr=Jump] target=0o0076001407 (0x00f80307)`.
4. **Execution in Subroutine `0o0777401407`**:
   At `0o0777401407`, the CPU executed `RestoreBindingStack`, `SetToCdrPushCar`, and `BranchFalseAndNoPopElseNoPopExtraPop DEST[+426]` (`0o0777401410`). Because `TOS` was `Nil`, it jumped +426 halfwords to `0o0777401735`.
5. **Cycle 22 at `0o0777401735`**:
   `0o0777401735: [CALL IndirectPrefetch cdr=Jump] target=0o0076000003 (0x00f80003)`.

### 3.3 What is `0o0777401735`?
Function `0o0777401703..0o0777401741` is an internal FEP hardware probing routine.
Look at the calls in this routine:
```text
0o0777401706: CallIndirect target=0x00f80003  (Word 3: *BOOT-STACK-SIZE*)
0o0777401712: CallIndirect target=0x00f80003  (Word 3: *BOOT-STACK-SIZE*)
0o0777401716: CallIndirect target=0x00f86103  (Word 0o61003)
0o0777401724: CallIndirect target=0x00f86003  (Word 0o60003)
0o0777401732: CallIndirect target=0x00f86303  (Word 0o63003)
0o0777401735: CallIndirect target=0x00f80003  (Word 3: *BOOT-STACK-SIZE*)
```
Notice that every single call targets `0x00F8xx03` (Word 3 in the lower PROM, or Word 3 in the upper PROM blocks)!
In hardware FEP diagnostics, calling a monitored configuration cell (`*BOOT-STACK-SIZE*`) generates a hardware trap or probe to verify the memory sizing logic.

When executed without a trap handler, the CPU **must halt honestly** with:
`Err("call-indirect-non-callable-target: target at Address(0o0777400003) is MonitorForward")`.

---

## 4. Exact Code Blueprints for `crates/xl1200-emu/src/cpu.rs`

Below are the exact, production-ready implementation blueprints to remediate `cpu.rs`.

### 4.1 Blueprint 1: Strict Callee Validation & Deferred Call Frame Allocation in `CallIndirect`
Replace lines 323–359 of `crates/xl1200-emu/src/cpu.rs` with:

```rust
                DataType::CallIndirect | DataType::IndirectPrefetch => {
                    let target_vma = word.data();
                    let mut phys_addr = Self::resolve_target_address(target_vma);
                    let mut target_fn = bus.read_word(phys_addr);

                    // Follow authentic forwarding pointers (OneQForward, HeaderForward, ElementForward)
                    // Up to 8 hops to protect against cyclic pointer structures.
                    // CRITICAL: MonitorForward (0o01) is NOT a forwarding pointer; it triggers a monitor trap.
                    for _ in 0..8 {
                        if target_fn.tag() == DataType::OneQForward
                            || target_fn.tag() == DataType::HeaderForward
                            || target_fn.tag() == DataType::ElementForward
                        {
                            phys_addr = Self::resolve_target_address(target_fn.data());
                            target_fn = bus.read_word(phys_addr);
                        } else {
                            break;
                        }
                    }

                    // Strict positive callee validation per Ivory architecture spec (opdef.lisp & emulator.c):
                    // Only genuine compiled functions, direct PC entry points, generic functions,
                    // or packed instruction words are callable.
                    let is_callee = target_fn.tag() == DataType::CompiledFunction
                        || target_fn.tag() == DataType::EvenPc
                        || target_fn.tag() == DataType::OddPc
                        || target_fn.tag() == DataType::GenericFunction
                        || target_fn.tag_bits() >= 0o60;

                    if !is_callee {
                        // NON-CALLABLE TARGET:
                        // Do NOT push a call frame! Do NOT advance SP! Do NOT assert cr.call-started!
                        // Raise an illegal operand exception / halt cleanly.
                        return Err(format!(
                            "call-indirect-non-callable-target: target at {:?} has non-executable tag {:?} (data=0x{:08x})",
                            phys_addr, target_fn.tag(), target_fn.data()
                        ));
                    }

                    // CALLEE CONFIRMED VALID:
                    // Push 2-word call frame header (Continuation + Control Register) to stack
                    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
                    self.push_call_frame(bus, ret_pc);

                    let (entry_addr, phase) = Self::resolve_function_entry(target_fn, phys_addr);
                    let phase_tag = if phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
                    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, phase_tag, entry_addr.0));

                    if word.cdr() == CdrCode::Jump {
                        // Tail-call / Jump call: Branch immediately to callee entry point
                        self.state.pc = Pc::new(entry_addr, phase);
                    } else {
                        // Normal call: Continuation is set; advance sequentially to evaluate arguments
                        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
                    }
                }
```

---

### 4.2 Blueprint 2: `resolve_target_address` Corrections
Replace lines 250–264 of `crates/xl1200-emu/src/cpu.rs` with:

```rust
    /// Resolve a raw 32-bit address (VMA/PMA/BootROM) to a physical bus address.
    #[inline]
    pub fn resolve_target_address(raw_addr: u32) -> Address {
        // 1. Boot ROM virtual pointers (high 13 bits == 0x00F8):
        // Maps 0x00F8_0000..0x00F8_FFFF to BOOT_ROM_START (offset < 64K words)
        if (raw_addr & 0xFFF8_0000) == 0x00F8_0000 {
            let offset = raw_addr & 0x7_FFFF;
            Address::BOOT_ROM_START + offset
        }
        // 2. Zone 31 physical mapping:
        // ZONE31_VMA_BASE is 0xF800_0000 (31 << 27). Strips Zone 31 prefix to yield PMA.
        // NOTE: Fixed octal typo (0o3700000000 was 29 bits / 0x1F00_0000).
        else if raw_addr >= Address::ZONE31_VMA_BASE {
            Address(raw_addr & 0x07FF_FFFF)
        }
        // 3. Virtual ROM pointers in alternate zone (0x0500_xxxx):
        // Strictly checks the 0x0500 prefix rather than arbitrary 512K RAM boundary modulo.
        else if (raw_addr & 0xFFFF_0000) == 0x0500_0000 {
            Address::BOOT_ROM_START + (raw_addr & 0x7_FFFF)
        }
        // 4. Default: Canonical address
        else {
            Address(raw_addr)
        }
    }
```

---

### 4.3 Blueprint 3: Unconditional Type Checking in `Setup1DArray`
Replace lines 1029–1041 of `crates/xl1200-emu/src/cpu.rs` with:

```rust
            op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
                let arr_ptr = self.read_operand(inst, bus);
                // Unconditionally reject non-array operands across ALL addressing modes.
                // Facade mode bifurcation (inst.addressing_mode() == SP) is completely eliminated.
                if arr_ptr.tag() != DataType::Array && arr_ptr.tag() != DataType::String {
                    return Err(format!("setup-array-operand-not-array: got {:?}", arr_ptr.tag()));
                }
                let header = bus.read_word(Address(arr_ptr.data()));
                ...
            }
```

---

### 4.4 Blueprint 4: Protection Against Unmapped Memory Execution
Replace lines 371–375 of `crates/xl1200-emu/src/cpu.rs` with:

```rust
                _ => {
                    // Fullword instruction dispatch / constant push:
                    // Per opdef.lisp lines 412-419, structural headers and unmapped storage (Null)
                    // are :illegal-instruction opcodes and must halt execution immediately.
                    if matches!(
                        word.tag(),
                        DataType::Null
                            | DataType::MonitorForward
                            | DataType::HeaderP
                            | DataType::HeaderI
                            | DataType::OneQForward
                            | DataType::HeaderForward
                            | DataType::ElementForward
                            | DataType::GcForward
                    ) {
                        return Err(format!(
                            "illegal-instruction: attempted execution of non-code tag {:?} (word=0x{:08x}) at PC {:?}",
                            word.tag(), word.data(), current_pc
                        ));
                    }

                    // Valid immediate literal: push to stack and advance PC sequentially
                    self.push_stack(bus, word);
                    self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
                }
```

---

### 4.5 Blueprint 5: Tag Enum Shift in `crates/ivory-core/src/types.rs`
In `crates/ivory-core/src/types.rs`, document and correct the DTP tag mapping to match `ivory.h` and `opdef.lisp`:
```rust
    Null = 0o00,
    MonitorForward = 0o01,
    HeaderP = 0o02,
    HeaderI = 0o03,
    ExternalValueCellPointer = 0o04, // <-- Restored canonical Ivory tag
    OneQForward = 0o05,              // <-- 0o05 in authentic Ivory
    HeaderForward = 0o06,            // <-- 0o06 in authentic Ivory
    ElementForward = 0o07,           // <-- 0o07 in authentic Ivory
```

---

## 5. Architectural Guidance for Milestone 4 Remediation

1. **Cycle 22 Halting is the Honest, Spec-Compliant Behavior**:
   When `CallIndirect` targets Word 3 (`0o0777400003`, `*BOOT-STACK-SIZE*`), the CPU encountering `MonitorForward` and stopping with `Err("call-indirect-non-callable-target...")` is **correct and authentic**. The previous worker's artificial diversion into Word 0 was a fabricated workaround.
2. **Dual-Mode Architecture**:
   - As established in `docs/macivory-vs-xl1200-fep.md`, `IFEP-Kernel` (`docs/reference/macivory/fep/IFEP-Kernel`, 49,019 words) is the full, complete FEP operating system.
   - For Milestone 4 standalone booting, the disk formatting tool (`ivory-disk`) packages `IFEP-Kernel` onto the virtual disk partition.
   - The FEP PROM bootloader sequence must probe the storage controller (WD33C93 SCSI or Merlin ESDI) and load `IFEP-Kernel` into RAM, transferring execution to the kernel entry point (`0xd13b`).
3. **Strict Bounds Assertions**:
   Boot integration tests must assert that PC remains strictly within authentic binary limits (`Address::BOOT_ROM_START..=Address::BOOT_ROM_START + rom.word_count() as u32` or mapped kernel RAM). Stepping out of bounds or executing `DataType::Null` must fail immediately.

