# Remediation Report: MacIvory Cycle 116 Halt Diagnosis & Fix Recommendations

**Agent**: Remediation Explorer 2  
**Date**: 2026-09-05  
**Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_m1_rem_2/`  
**Target Command**: `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`  
**Exit Status**: Halts at Cycle 116 with `Error: CPU is halted` at `PC=0o0777435553:even`.

---

## 1. Executive Summary

When running `xl1200-emu` in MacIvory coprocessor mode, execution halts at Cycle 116 on instruction `Halt` at `PC=0o0777435553:even`.
Our trace and disassembly analysis proves conclusively that **`PC=0o0777435553` is NOT executable code**. It is non-executable function metadata/debugging data inside a compiled function descriptor table in `Device-PROM`.

The CPU arrives at this invalid location due to a 3-stage failure cascade:
1. **Stack Corruption & Spurious Branch (Cycles 102–103)**: At Cycle 102 (`PC=0o0777435717:even`), instruction `Setup1DArray FP[0x00]` executes. The emulator stub in `crates/xl1200-emu/src/cpu.rs:806` pushes only a single `Fixnum(0)` instead of the **4 words** mandated by the Ivory architecture (`array`, `control-word`, `locative`, `limit`). At Cycle 103 (`PC=0o0777435717:odd`), `BranchTrueExtraPop DEST[-224]` checks TOS; because `Fixnum(0)` is non-NIL (truthy), it branches backwards 112 words into `PC=0o0777435537:odd`.
2. **Function Trailer & Metadata Fall-Through (Cycles 105–113)**: At Cycle 105 (`PC=0o0777435540:even`), instruction `Add FP[0x12]` executes with `CdrCode::Jump`, marking the end of that routine's code. Word `0o0777435541` begins the non-executable function trailer (`[NIL cdr=Illegal]`), followed by symbols, lists, a `HEADER-I` word (`0o0777435547`), and a `COMPILED-FUNCTION` descriptor (`0o0777435550`). Because `cpu.rs:286` unconditionally pushes all tags `< 0o60` as constants and increments `PC += 1`, the CPU blindly walks across the function trailer into data.
3. **Sequential Execution of Function Descriptor (Cycles 114–116)**: The CPU decodes raw data words as instructions: Cycle 114 executes `TypeMember1 FP[0x4d]` (unimplemented, no-ops), Cycle 115 executes `CallIndirect target=0o076001000` (which advances `PC += 1`), and Cycle 116 hits word `[Next:65:0x09c0be4c]` at `0o0777435553`, where bits `<17:10>` happen to be `0o057` (`op::HALT`), stopping the CPU.

In addition, an underlying root cause predisposed this sequence: the hardcoded reset vector byte-swapping heuristic in `cpu.rs:75` erroneously mangled the 32-bit entry address in MacIvory mode, starting execution at `0o0777435721` instead of `0o0777550473`.

---

## 2. Empirical Cycle Trace (Cycles 100 to 120)

Below is the verbatim instruction execution trace captured via `xl1200-emu --macivory -s 120 -t --no-gui`:

```text
[CYCLE 00000100] PC=0o0777435716:even [Word: [Next:76:0x31100182], Inst: 0o0602]
  OP:    Car                      LP[0x82]
  STATE: SP=0o0000020064 FP=0o0000020000 LP=0o0000020000 TOS=[Jump:10:0x00000271]

[CYCLE 00000101] PC=0o0777435716:odd [Word: [Next:76:0x31100182], Inst: 0o706104]
  OP:    SpareOp343               FP[0x44]
  STATE: SP=0o0000020065 FP=0o0000020000 LP=0o0000020000 TOS=[Next:24:0x00000000]

[CYCLE 00000102] PC=0o0777435717:even [Word: [Next:63:0x3c800c00], Inst: 0o6000]
  OP:    Setup1DArray             FP[0x00]
  STATE: SP=0o0000020065 FP=0o0000020000 LP=0o0000020000 TOS=[Next:24:0x00000000]

[CYCLE 00000103] PC=0o0777435717:odd [Word: [Next:63:0x3c800c00], Inst: 0o147440]
  OP:    BranchTrueExtraPop       DEST[-224]
  STATE: SP=0o0000020066 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00000000]

[CYCLE 00000104] PC=0o0777435537:odd [Word: [Next:64:0x09000272], Inst: 0o201100]
  OP:    Push                     SP[-191]
  STATE: SP=0o0000020064 FP=0o0000020000 LP=0o0000020000 TOS=[Jump:10:0x00000271]

[CYCLE 00000105] PC=0o0777435540:even [Word: [Jump:76:0xfd1b0012], Inst: 0o600022]
  OP:    Add                      FP[0x12]
  STATE: SP=0o0000020065 FP=0o0000020000 LP=0o0000020000 TOS=[Next:00:0x00000000]

[CYCLE 00000106] PC=0o0777435541:even [Word: [Illegal:24:0x04f80300], Inst: FULLWORD]
  OP:    PushConstant [Illegal:24:0x04f80300]
  STATE: SP=0o0000020065 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x0400804b]

[CYCLE 00000107] PC=0o0777435542:even [Word: [Next:30:0x00fc6700], Inst: FULLWORD]
  OP:    PushConstant [Next:30:0x00fc6700]
  STATE: SP=0o0000020066 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:24:0x04f80300]

[CYCLE 00000108] PC=0o0777435543:even [Word: [Illegal:30:0x00fc5f00], Inst: FULLWORD]
  OP:    PushConstant [Illegal:30:0x00fc5f00]
  STATE: SP=0o0000020067 FP=0o0000020000 LP=0o0000020000 TOS=[Next:30:0x00fc6700]

[CYCLE 00000109] PC=0o0777435544:even [Word: [Next:30:0x06fb084e], Inst: FULLWORD]
  OP:    PushConstant [Next:30:0x06fb084e]
  STATE: SP=0o0000020070 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:30:0x00fc5f00]

[CYCLE 00000110] PC=0o0777435545:even [Word: [Illegal:25:0x00f8e44b], Inst: FULLWORD]
  OP:    PushConstant [Illegal:25:0x00f8e44b]
  STATE: SP=0o0000020071 FP=0o0000020000 LP=0o0000020000 TOS=[Next:30:0x06fb084e]

[CYCLE 00000111] PC=0o0777435546:even [Word: [Illegal:25:0x00f80f00], Inst: FULLWORD]
  OP:    PushConstant [Illegal:25:0x00f80f00]
  STATE: SP=0o0000020072 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:25:0x00f8e44b]

[CYCLE 00000112] PC=0o0777435547:even [Word: [Next:03:0x0400e94b], Inst: FULLWORD]
  OP:    PushConstant [Next:03:0x0400e94b]
  STATE: SP=0o0000020073 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:25:0x00f80f00]

[CYCLE 00000113] PC=0o0777435550:even [Word: [Illegal:34:0x00f803fc], Inst: FULLWORD]
  OP:    PushConstant [Illegal:34:0x00f803fc]
  STATE: SP=0o0000020074 FP=0o0000020000 LP=0o0000020000 TOS=[Next:03:0x0400e94b]

[CYCLE 00000114] PC=0o0777435551:even [Word: [Jump:60:0x0d00844d], Inst: 0o102115]
  OP:    TypeMember1              FP[0x4d]
  STATE: SP=0o0000020075 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:34:0x00f803fc]

[CYCLE 00000115] PC=0o0777435552:even [Word: [Jump:56:0x00f80200], Inst: FULLWORD]
  OP:    CallIndirect target=0o076001000
  STATE: SP=0o0000020075 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:34:0x00f803fc]

[CYCLE 00000116] PC=0o0777435553:even [Word: [Next:65:0x09c0be4c], Inst: 0o137114]
  OP:    Halt                     SP[-179]
  STATE: SP=0o0000020077 FP=0o0000020000 LP=0o0000020000 TOS=[Next:10:0x00400001]
Error: CPU is halted
```

---

## 3. Disassembly & Memory Map of the Target Region

Disassembly of `Device-PROM` from `0o0777435537` to `0o0777435555`:

| Address | Word Format & Tag | Disassembly / Content | Significance |
|---|---|---|---|
| `0o0777435537` | `[PACKED cdr=Next]` | Even: `Car SP[-141]` \| Odd: `Push SP[-191]` | Destination of spurious Cycle 103 branch |
| `0o0777435540` | `[PACKED cdr=Jump]` | Even: `Add FP[0x12]` \| Odd: `SpareOp357 IMM[0x46]` | End of executable routine (cdr=Jump) |
| `0o0777435541` | `[NIL cdr=Illegal]` | `0x04f80300` | Start of non-executable function trailer |
| `0o0777435542` | `[SYMBOL cdr=Next]` | `0o0077063400 (0x00fc6700)` | Symbol literal constant |
| `0o0777435543` | `[SYMBOL cdr=Illegal]` | `0o0077057400 (0x00fc5f00)` | Symbol literal constant |
| `0o0777435544` | `[SYMBOL cdr=Next]` | `0o0676604116 (0x06fb084e)` | Symbol literal constant |
| `0o0777435545` | `[LIST cdr=Illegal]` | `0o0076162113` | List literal constant |
| `0o0777435546` | `[LIST cdr=Illegal]` | `0o0076007400` | List literal constant |
| `0o0777435547` | `[HEADER-I cdr=Next]` | `total_size=59723 suffix_size=256` | Function object header of next descriptor |
| `0o0777435550` | `[COMPILED-FUNCTION cdr=Illegal]` | `entry=0o0076001774 (0x00f803fc)` | Entry vector pointing to `0o0777401774` |
| `0o0777435551` | `[PACKED cdr=Jump]` | Even: `TypeMember1 FP[0x4d]` \| Odd: `Car IMM[0x40]` | Parameter / flavor method specifier |
| `0o0777435552` | `[CALL IndirectPrefetch cdr=Jump]` | `target=0o0076001000 (0x00f80200)` | Linked call reference in descriptor |
| `0o0777435553` | `[PACKED cdr=Next]` | Even: `Halt SP[-179]` \| Odd: `Block0Read SP[-143]` | **RAW DATA**: `0x09c0be4c` -> opcode `0o057` = `HALT` |

### Key Insight:
`0o0777435550` is a function descriptor whose actual entry point is `0o0777401774` (`0x00f803fc`). The subsequent words are **not code to be executed sequentially**; they are metadata descriptors. Sequential fall-through occurred solely because the CPU was led astray by bad branching and treated data words as literal pushes.

---

## 4. Root Cause Analysis

### Root Cause 1: Incomplete `SETUP_1D_ARRAY` & `SETUP_FORCE_1D_ARRAY` Implementation
- **Location**: `crates/xl1200-emu/src/cpu.rs:806–810`
- **Current Code**:
  ```rust
  op::SETUP_1D_ARRAY => {
      let arr = self.read_operand(inst, bus);
      let _len = bus.read_word(Address(arr.data()));
      self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, 0));
  }
  ```
- **Architectural Specification**:
  - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~:220`:
    ```lisp
    (defopcode setup-1d-array 3 (1 4 (lp fp sp pop signed)))
    (defopcode setup-force-1d-array 4 (1 4 (lp fp sp pop signed)))
    ```
    Note `(1 4 ...)`: 1 operand, **4 output stack values**!
  - `linux-vlm/c-emulator/emulator.c:2498–2518`:
    Leaves 4 values on stack: `array`, `control-word`, `locative`, `limit`.
    ```c
    vma = MemoryReadHeader(op2->DATA.u, &header);
    PushConstant(TagType(op2->TAG), vma);
    PushFixnum(SetArrayRegisterEventCount(ps->ArrayEventCount, header.DATA.u));
    PushConstant(TypeLocative, vma + 1);
    PushFixnum(ArrayShortLength(header.DATA.u));
    ```
- **Impact**: Pushing 1 word instead of 4 corrupts stack offset alignment for all subsequent SP-relative operations by 3 words and leaves `Fixnum(0)` on TOS. At Cycle 103, `BranchTrueExtraPop` sees non-NIL `Fixnum(0)` and takes an erroneous branch into `0o0777435537`.

### Root Cause 2: Unimplemented `TYPE_MEMBER_0`..`7` & `TYPE_MEMBER_NO_POP`
- **Location**: `crates/xl1200-emu/src/cpu.rs:1065` (falls into `_ => {}`)
- **Architectural Specification**:
  - `linux-vlm/c-emulator/emulator.c:1509–1540`:
    `typep-member` tests if TOS type matches an immediate bitmask:
    ```c
    short n = (cp->operand >> 8) & 0x0F;
    short mask = cp->operand & 0xFF;
    short dtp = ((int) TagType(sp->TAG)) - (n * 4);
    SetPredicate((0 <= dtp) && (dtp <= 7) && ((1 << dtp) & mask));
    ```
- **Impact**: Being unimplemented, `TypeMember` silently leaves TOS unmodified instead of replacing it with `T` or `Nil`. At Cycle 114 and Cycle 5, subsequent conditional branch decisions act on uninitialized/stale data.

### Root Cause 3: Unimplemented `ROT` (`0o0220`)
- **Location**: `crates/xl1200-emu/src/cpu.rs`
- **Architectural Specification**:
  - `linux-vlm/c-emulator/emulator.c:2014–2023`:
    ```c
    int places = op2->DATA.s & 0x1F;
    sp->DATA.u = ((sp->DATA.u << places) | (sp->DATA.u >> (32 - places)));
    ```
- **Impact**: At Cycle 47, `Rot SP[-156]` silently no-ops, failing to rotate the word on TOS. At Cycle 48, `BranchTrueAndNoPop DEST[+499]` tests TOS and takes an erroneous jump into `0o0777435647`.

### Root Cause 4: Sequential Execution of Non-Executable Function Metadata
- **Location**: `crates/xl1200-emu/src/cpu.rs:285–293`
- **Current Code**:
  Any word with tag `< 0o60` that is not a recognized Call instruction is pushed to TOS, and `PC` is incremented by 1 word.
- **Architectural Invariant**:
  - Words with `CdrCode::Illegal` (`1`), `DataType::HeaderI` (`0o03`), `DataType::HeaderP` (`0o02`), or `DataType::CompiledFunction` (`0o34`) occurring in sequential execution flow (outside call target dispatch) represent non-executable metadata/function trailers.
  - Stepping sequentially across a function trailer or header into a subsequent function object violates control flow safety and should trigger an illegal instruction trap or fault.

### Root Cause 5: Reset Vector Byte-Swapping Heuristic in MacIvory Mode
- **Location**: `crates/xl1200-emu/src/cpu.rs:74–77`
- **Current Code**:
  ```rust
  let raw_data = reset_word.data();
  // Hardware reset vector in EPROMs has byte-swapped low 16-bit offset
  let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF;
  let target_addr = Address::BOOT_ROM_START + target_idx;
  self.state.pc = Pc::new(target_addr, Phase::Even);
  ```
- **Architectural Invariant**:
  - Byte swapping `(b0 << 8) | b1` was an empirical workaround for the physical XL1200 27C512 EPROM dump (`fep330/rom.dump`), where `0x622b` was swapped to `0x2b62`.
  - In MacIvory mode, `reset_word` at `0o0777400100` has raw data `0x00f8d13b`.
  - Applying byte swapping turns `0xd13b` into `0x3bd1` (`0o35721`), forcing the initial PC to `0o0777435721` (which is inside `Device-PROM` driver table).
  - Without byte swapping, `0xd13b` is `53,563` words (`0o150473`), pointing to `0o0777550473` inside `IFEP-Kernel` (which `LifeSupportManager` loaded into RAM above `Device-PROM` at offset 17,120 + 36,443).

---

## 5. Actionable Recommendations for Worker M1

### Recommendation 1: Implement Authentic `SETUP_1D_ARRAY` & `SETUP_FORCE_1D_ARRAY`
Implement the 4-word stack return per `opdef.lisp:220` and `emulator.c:2503–2518`:
```rust
op::SETUP_1D_ARRAY | op::SETUP_FORCE_1D_ARRAY => {
    let arr = self.read_operand(inst, bus);
    let vma = arr.data();
    let header = bus.read_word(Address(vma));
    let array_tag = arr.tag();
    let length = header.data() & 0x00FF_FFFF; // ArrayShortLength or header format
    let control_word = header.data();
    
    // Push 4 values: array, control-word, locative to elements, limit
    self.push_stack(bus, Word::new(CdrCode::Next, array_tag, vma));
    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, control_word));
    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Locative, vma + 1));
    self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, length));
}
```

### Recommendation 2: Implement `TYPE_MEMBER_0`..`7` and `TYPE_MEMBER_NO_POP`
Implement opcode range `0o040`..`0o047` (`TypeMember0`..`TypeMember7`) and `TypeMemberNoPop` per `emulator.c:1509–1525`:
```rust
op::TYPE_MEMBER_0..=op::TYPE_MEMBER_7 => {
    let n = (inst.opcode - op::TYPE_MEMBER_0) as i32;
    let mask = (inst.raw & 0xFF) as u32;
    let tos = self.pop_stack(bus);
    let dtp = (tos.tag_bits() as i32) - (n * 4);
    let is_member = (0..=7).contains(&dtp) && (((1 << dtp) & mask) != 0);
    let result_tag = if is_member { DataType::Symbol } else { DataType::Nil };
    let result_data = if is_member { 0x00fc0001 } else { 0 }; // T vs NIL
    self.push_stack(bus, Word::new(CdrCode::Next, result_tag, result_data));
}
```

### Recommendation 3: Implement `ROT` (`0o0220`)
Implement 32-bit left rotation per `emulator.c:2014–2023`:
```rust
op::ROT => {
    let op2 = self.read_operand(inst, bus);
    let places = (op2.data() & 0x1F) as u32;
    let tos = self.pop_stack(bus);
    let rotated = if places == 0 {
        tos.data()
    } else {
        (tos.data() << places) | (tos.data() >> (32 - places))
    };
    self.push_stack(bus, Word::new(tos.cdr(), tos.tag(), rotated));
}
```

### Recommendation 4: Trap or Reject Non-Executable Function Trailers
In `cpu.rs` fullword literal dispatch (tag `< 0o60`), check for non-executable metadata:
- If `word.tag() == DataType::HeaderI` or `DataType::HeaderP`, or `word.cdr() == CdrCode::Illegal` when advancing sequentially across function boundaries, do NOT treat as constant pushes. Trigger an illegal execution fault or stop stepping.

### Recommendation 5: Scope Reset Vector Byte Swapping to Physical EPROMs Only
In `cpu.rs:72–78`, condition the byte swap so it applies ONLY to XL1200 physical EPROMs, NOT MacIvory:
```rust
if reset_word.tag() == DataType::CompiledFunction {
    let raw_data = reset_word.data();
    let target_idx = if is_physical_eprom {
        (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF
    } else {
        raw_data & 0x7_FFFF
    };
    let target_addr = Address::BOOT_ROM_START + target_idx;
    self.state.pc = Pc::new(target_addr, Phase::Even);
}
```
In MacIvory mode, `raw_data & 0x7_FFFF` is `0xd13b` (`0o150473`), pointing to the actual kernel entry point at `0o0777550473` in RAM.
