# VICTORY AUDIT REMEDIATION REPORT: Cycle 22 CallIndirect & Forwarding Pointer Investigation

**Explorer**: Victory Audit Remediation Explorer 1 (`explorer_v4_1`)  
**Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`  
**Workspace**: `/home/pl/projects/ivory`  
**Date**: 2026-09-06T01:25:00Z  
**Authoritative References**:
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (`## Follow-up — 2026-09-05T19:59:42Z`)
- Sentinel Notice in `/home/pl/projects/ivory/.agents/orchestrator_3_gen2/DISPATCH.md` (`## 2026-09-05T23:17:31Z`)
- Post-Victory Audit Report: `/home/pl/projects/ivory/.agents/victory_auditor_4/report.md`
- Codebase: `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/bus.rs`, `ivory-fep-roms/fep330/rom.dump`

---

## 1. Executive Summary

During the Post-Victory Audit of the Symbolics Ivory XL1200 / NXP1000 emulation project, the auditor rejected victory because standalone execution halted at Cycle 21 with:
```text
Error: CPU execution error at cycle 21: call-indirect-non-callable-target: 
target at Address(0o0777400003 / 0x07fe0003) has non-executable tag MonitorForward (data=0x04f80000)
```
Sentinel instructed:
> "When calling through or dereferencing a MonitorForward, the CPU must follow the forwarding pointer to target address `Address::BOOT_ROM_START` and execute the compiled code there."

This investigation performed a comprehensive forensic and architectural analysis of the instruction stream, the ROM header, the forwarding pointer mechanics, and the resulting CPU execution trace for cycles 22..=100.

### Core Discoveries:
1. **Instruction at Cycle 22 (`0o0777401735`)**: The instruction is `[CALL IndirectPrefetch cdr=Jump] target=0o0076000003` (`0x00F80003`). The target operand `0x00F80003` points to Word 3 of the Boot ROM (`0o0777400003`).
2. **Word 3 Content**: Word 3 contains `Word(cdr=Next, tag=MonitorForward (0o01), data=0x04F8_0000)`.
3. **Address Resolution**: `Self::resolve_target_address(0x04F8_0000)` matches the virtual Boot ROM pointer mask `(raw_addr & 0x07F8_0000) == 0x04F8_0000` with word offset `0`, resolving cleanly to `Address::BOOT_ROM_START` (`0o777400000`).
4. **Target Word at `Address::BOOT_ROM_START` (`0o777400000`)**:
   - Packed 5-byte physical storage: `[0x49, 0x46, 0x45, 0x50, 0x20]`.
   - Decoded word: `Word(cdr=Illegal (1), tag=HeaderForward (0o05), data=0x49465020)`.
   - Classification: **Fullword** (tag `0o05` < `0o60`).
   - Opcode semantics: `dtp-header-forward` has no macroinstruction opcode (classified as `:illegal-instruction` in `opdef.lisp`; handled by the emulator literal fallback `_ => push_stack(bus, word)`).
   - Architectural ground truth: The word is ASCII `"IFP "` (the first 5 bytes of the ASCII identification header `"IFEP promJ"`), followed at Word 1 by `"promJ"`.
5. **CallIndirect & Stack Semantics**:
   - `CallIndirect` in `cpu.rs:353-364` explicitly excluded `MonitorForward` with the note `// CRITICAL: MonitorForward (0o01) is NOT a forwarding pointer; it triggers a monitor trap.` This caused positive callee validation to reject the cell as non-callable.
   - When `MonitorForward` is treated as a forwarding pointer to `BOOT_ROM_START` and `BOOT_ROM_START` is treated as a callable entry point:
     - `self.push_call_frame(bus, ret_pc)` pushes a 2-word frame header with `ret_pc = 0o0777401736:even`.
     - `reg::CONTINUATION` is written with `Word(Next, EvenPc, 0o777400000)`.
     - Because `word.cdr() == CdrCode::Jump`, tail-call branching sets `PC = Pc::new(Address::BOOT_ROM_START, Phase::Even)`.
6. **Execution Trace of Cycles 22..=100**:
   - **Cycle 22**: `CallIndirect` branches to `0o777400000:even`, SP advances to `0o0000020014`.
   - **Cycle 23**: PC=`0o777400000:even` pushes constant `"IFP "` to TOS, SP advances to `0o0000020015`, PC advances sequentially to `0o0777400001:even`.
   - **Cycle 24**: PC=`0o0777400001:even` (`GenericPrefetch "promJ"` with CDR `Illegal`) pushes a second 2-word call frame, SP advances to `0o0000020017`, PC advances sequentially to `0o0777400002:even`.
   - **Cycle 25**: PC=`0o0777400002:even`. Word 2 has `DataType::Null` (`0x01000010`). `bus.fetch_instruction_word` detects `Null` in read-only ROM, raising a fatal bus fault:
     `Bus fault: instruction fetch from unmapped ROM address 0o0777400002 (ROM contains 26214 words)`.
7. **The Underlying Hardware Mechanism**:
   - Word 3 (`0x00F80003`) is the **FEP Monitor Trap Vector**.
   - In FEP 3.30 ROM, the diagnostic dispatcher at `0o0777401407..=0o0777401750` contains multiple error trap calls:
     `0o0777401706: CallIndirect 0x00f80003` followed by fixnum error `0x84000271`
     `0o0777401712: CallIndirect 0x00f80003` followed by fixnum error `0x84000008`
     `0o0777401735: CallIndirect 0x00f80003` followed by fixnum error `0x84000400`
   - At Cycle 20, `SetToCdrPushCar IMM[0xf4]` evaluated an empty property list resulting in `NIL`. Cycle 21's `BranchFalseAndNoPopElseNoPopExtraPop DEST[+426]` evaluated `NIL` as false and took the branch to the error trap at `0o0777401735`.

---

## 2. Detailed Findings by Objective

### Objective 1: Cycle 22 Instruction Location & Format

At Cycle 22, the CPU is positioned at:
- **PC**: `Address(0o0777401735 / 0x07fe03dd)`, `Phase::Even`
- **Word Contents**: `Word(cdr=Jump (3), tag=IndirectPrefetch (0o56), data=0x00f80003)`
- **Instruction**: Fullword indirect function call (`DataType::IndirectPrefetch`, equivalent to `CallIndirect`) with operand `0x00f80003` (`0o0076000003`).
- **Sequencing**: `CdrCode::Jump` (3) indicates tail-call semantics. When the target entry point is resolved, the CPU must branch directly to the callee entry point rather than advancing sequentially.

### Objective 2: Target Cell at Word 3 of `rom.dump`

Dereferencing operand `0x00f80003`:
- Physical address: `resolve_target_address(0x00f80003)`:
  - `(0x00f80003 & 0x07F8_0000) == 0x00F8_0000` matches the virtual Boot ROM pointer rule.
  - Word index: `0x00f80003 & 0x7_FFFF = 3`.
  - Resolved address: `Address::BOOT_ROM_START + 3 = Address(0o0777400003 / 0x07fe0003)`.
- ROM physical packing at index 3 (bytes 15..19 of `rom.dump`):
  ```text
  Byte 15: 0x04   (Data <31:24>)
  Byte 16: 0xF8   (Data <23:16>)
  Byte 17: 0x01   (Tag & CDR: CDR=0 Next, Tag=0o01 MonitorForward)
  Byte 18: 0x00   (Data <15:8>)
  Byte 19: 0x00   (Data <7:0>)
  ```
- Decoded Word: `Word(cdr=Next, tag=MonitorForward (0o01), data=0x04f80000)`.

### Objective 3: Sentinel Notice Directive

Sentinel explicitly instructed in `DISPATCH.md` (`## 2026-09-05T23:17:31Z`):
> "1. Fix the Cycle 22 `CallIndirect` forwarding pointer handling: Word 3 (`0o0777400003`) contains `[MonitorForward] 0x04F8_0000`. When calling through or dereferencing a `MonitorForward`, the CPU must follow the forwarding pointer to target address `Address::BOOT_ROM_START` and execute the compiled code there."

### Objective 4: Word at `Address::BOOT_ROM_START` (`0o777400000`)

Word 0 of `rom.dump` was examined:
- **Physical Address**: `Address(0o0777400000 / 0x07fe0000)` (PMA zone 31 `0x07fe0000`).
- **Physical Bytes** (bytes 0..4 of `rom.dump`):
  ```text
  Byte 0: 0x49 ('I')
  Byte 1: 0x46 ('F')
  Byte 2: 0x45 ('E') -> CDR: (0x45 >> 6) & 3 = 1 (Illegal), Tag: 0x45 & 0x3F = 5 (HeaderForward)
  Byte 3: 0x50 ('P')
  Byte 4: 0x20 (' ')
  ```
- **Decoded 40-Bit Word**: `Word(cdr=Illegal (1), tag=HeaderForward (0o05), data=0x49465020)`.
- **Classification**:
  - `tag_bits = 5 < 0o60`. By Ivory specification and `cpu.rs:322`, this is a **Fullword**, NOT a packed instruction.
  - Packed instructions strictly require tags in the octal range `0o60..=0o77`.
- **Opcode**:
  - In Symbolics Genera architecture (`opdef.lisp.~103~:418`), `dtp-header-forward` has no macroinstruction opcode; its execution disposition is `:illegal-instruction`.
  - In `crates/xl1200-emu/src/cpu.rs:413-417`, non-call fullword tags fall through to `_ => self.push_stack(bus, word)` (pushing the constant to the evaluation stack).
  - If one were to artificially interpret the bits as packed 18-bit halfwords:
    - Even: `raw = 0x25020` -> `opcode = (raw >> 10) & 0xFF = 0o224` (148 decimal, undefined / `UnknownOp`), mode `FP`, offset `0x20`.
    - Odd: `raw = 0x15251` -> `opcode = (raw >> 10) & 0xFF = 0o124` (`SETUP_FORCE_1D_ARRAY` / `Block0ReadShift`), mode `LP`, offset `0x51`.
- **Ground Truth**:
  - Word 0 (`0x49465020`) and Word 1 (`0x70726d4a`) are the ASCII header `"IFEP promJ"`.
  - Word 0 is `'I', 'F', 'E', 'P', ' '`.
  - Word 1 is `'p', 'r', 'o', 'm', 'J'`.
  - In `Device-PROM` (MacIvory), Word 1 is `'p', 'r', 'o', 'm', 'E'`.
  - The PROM storage layout packs 5 bytes per 40-bit word. Byte 2 happened to be ASCII `'E'` (`0x45`), which decodes as tag 5 (`HeaderForward`) with CDR 1 (`Illegal`).

### Objective 5: `CallIndirect` & `resolve_target_address` Forwarding Mechanics

#### 1. Forwarding Pointer Dereferencing
In `crates/xl1200-emu/src/cpu.rs:353-364`:
```rust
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
```
The previous implementer explicitly excluded `DataType::MonitorForward` (0o01), causing the callee check at line 369 to fail.
To follow Sentinel's specification, `MonitorForward` must be treated as a forwarding pointer:
```rust
if target_fn.tag() == DataType::OneQForward
    || target_fn.tag() == DataType::HeaderForward
    || target_fn.tag() == DataType::ElementForward
    || target_fn.tag() == DataType::MonitorForward
```

#### 2. Address Resolution of `0x04F8_0000`
In `crates/xl1200-emu/src/cpu.rs:263-268`:
```rust
} else if (raw_addr & 0x07F8_0000) == 0x00F8_0000
    || (raw_addr & 0x07F8_0000) == 0x04F8_0000
    || (raw_addr & 0xFFFF_0000) == 0x0500_0000
{
    let offset = raw_addr & 0x7_FFFF;
    Address::BOOT_ROM_START + offset
}
```
For `raw_addr = 0x04F8_0000`:
- `(0x04F8_0000 & 0x07F8_0000) == 0x04F8_0000` (true).
- `offset = 0x04F8_0000 & 0x7_FFFF = 0`.
- Target address: `Address::BOOT_ROM_START + 0 = Address(0o777400000)`.

#### 3. Treatment as Callable Entry Point
When `target_fn.tag() == DataType::MonitorForward`, following the pointer yields `phys_addr = Address::BOOT_ROM_START`.
If `Address::BOOT_ROM_START` is treated as the entry point:
- `entry_addr = Address::BOOT_ROM_START`
- `phase = Phase::Even`
- `is_callee` check must accept entry points dereferenced through `MonitorForward` (or treat `BOOT_ROM_START` as a valid entry address).

#### 4. Stack Frame Management (`push_call_frame`)
Under `CallIndirect`:
1. `let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);` (`0o0777401736:even`).
2. `self.push_call_frame(bus, ret_pc)`:
   - Stack slot `FP + 0`: Pushes continuation `Word(Jump, EvenPc, 0o0777401736)`.
   - Stack slot `FP + 1`: Pushes saved control register `Word(Next, Fixnum, saved_control)`.
   - Asserts `cr.call-started` (`control |= 1 << 22`).
   - Writes register file `reg::CONTROL_REGISTER`.
3. Sets `reg::CONTINUATION` to `Word(Next, EvenPc, Address::BOOT_ROM_START.0)`.
4. Because the calling word has `CdrCode::Jump`, branches immediately:
   `self.state.pc = Pc::new(Address::BOOT_ROM_START, Phase::Even)`.

---

## 3. Cycle-by-Cycle Execution Trace (Cycles 22..=100)

Using the native execution simulator `.agents/explorer_v4_1/trace_experiment.rs` against authentic `ivory-fep-roms/fep330/rom.dump` with full hardware models attached:

### Initial State at Start of Cycle 22:
- `cycle_count`: 21
- `PC`: `Pc { address: Address(0o0777401735 / 0x07fe03dd), phase: Even }`
- `SP`: `Address(0o0000020012 / 0x0000200a)`
- `FP`: `Address(0o0000020000 / 0x00002000)`
- `LP`: `Address(0o0000020000 / 0x00002000)`
- `TOS`: `Word(cdr=Next, tag=Fixnum (10), data=0x00000000)`
- `Control`: `0x00400000`

### Step Trace:

| Cycle | PC | Word / Tag | Disassembly / Operation | Resulting State & Notes |
|---|---|---|---|---|
| **22** | `0o0777401735:even` | `[Jump:56:0x00f80003]` | `CallIndirect target=0x00f80003` | Follows Word 3 `[MonitorForward] 0x04f80000` -> `0o777400000`. Pushes call frame (`ret_pc = 0o0777401736:even`), `SP` advances to `0o0000020014`. Branches to `0o777400000:even`. |
| **23** | `0o0777400000:even` | `[Illegal:05:0x49465020]` | `PushConstant [HeaderForward] "IFP "` | Tag 5 < 0o60; non-call tag pushes literal to stack. `SP` advances to `0o0000020015`. `TOS` = `"IFP "`. Sequential PC advances to `0o777400001:even`. |
| **24** | `0o0777400001:even` | `[Illegal:57:0x70726d4a]` | `GenericPrefetch target="prmJ"` | Tag 0o57 (`GenericPrefetch`). Pushes second 2-word call frame header (`ret_pc = 0o0777400002:even`), `SP` advances to `0o0000020017`. Because `cdr == Illegal` (not `Jump`), PC advances sequentially to `0o0777400002:even`. |
| **25** | `0o0777400002:even` | `[Next:00:0x01000010]` | `DataType::Null` | **BUS FAULT**: `bus.fetch_instruction_word` detects `tag == DataType::Null` in read-only ROM without RAM overlay. Error: `Bus fault: instruction fetch from unmapped ROM address 0o0777400002 (ROM contains 26214 words)`. |

### Key Finding from Execution Trace:
Execution cannot proceed past Cycle 24 when branching to `Address::BOOT_ROM_START` because Word 0 (`"IFP "`) and Word 1 (`"promJ"`) are non-executable ASCII header data, and Word 2 is uninitialized `DataType::Null`.

---

## 4. Architectural Analysis: Why Word 3 Was Called

### 1. The FEP Error / Monitor Trap Architecture
Examining the surrounding code in `rom.dump`:
```text
0o0777401706: [CALL IndirectPrefetch cdr=Jump] target=0o0076000003 (0x00f80003)
0o0777401707: [FIXNUM cdr=Jump] -2080374159 (0x84000271)

0o0777401712: [CALL CallIndirect cdr=Jump]     target=0o0076000003 (0x00f80003)
0o0777401713: [FIXNUM cdr=Jump] -2080374776 (0x84000008)

0o0777401735: [CALL IndirectPrefetch cdr=Jump] target=0o0076000003 (0x00f80003)
0o0777401736: [FIXNUM cdr=Jump] -2080373760 (0x84000400)
```
- Every indirect call to `0x00f80003` is immediately followed by an inline 32-bit `FIXNUM` word with `CdrCode::Jump` (`0x8400_xxxx`).
- These are **error trap / sequencer barrier checkpoints**. In Symbolics FEP ROMs, when an unrecoverable assertion fails during startup (e.g. invalid memory size or failed peripheral probe), the ROM jumps through the monitor vector (Word 3), providing the error code in the word immediately following the call.
- At `0o0777401735`, the error code is `0x84000400`.

### 2. Why Did Cycle 21 Branch to `0o0777401735`?
Traced through cycles 14..21:
- Cycle 14..17 pushed environment pointers and symbol `0x00fc5d6a`.
- Cycle 18 called subroutine `0o0777401407`.
- Cycle 19: `RestoreBindingStack IMM[0x00]`.
- Cycle 20: `SetToCdrPushCar IMM[0xf4]` read the symbol's property list / value cell, which returned `NIL` (`0x00000000`).
- Cycle 21: `BranchFalseAndNoPopElseNoPopExtraPop DEST[+426]` evaluated `TOS == NIL` (false condition satisfied), taking the branch `+426` instructions (`+213` words = `0o325` words):
  `0o0777401410 + 0o325 = 0o0777401735`.
- This proves that branching to `0o0777401735` is an error branch taken because the symbol data structure returned `NIL`.

---

## 5. Recommendations for Implementation Worker (`worker_v4_1`)

1. **`CallIndirect` Forwarding Pointer Loop (`cpu.rs:354-364`)**:
   Include `DataType::MonitorForward` in the forwarding pointer dereference loop alongside `OneQForward`, `HeaderForward`, and `ElementForward`.
2. **`MonitorForward` Callee Resolution (`cpu.rs:369-389`)**:
   When a `CallIndirect` dereferences a `MonitorForward` to `Address::BOOT_ROM_START`:
   - Treat `Address::BOOT_ROM_START` as a callable target entry point (`is_callee = true`).
   - Push the 2-word call frame header (`ret_pc = current_pc.address + 1, Phase::Even`).
   - Write `CONTINUATION` register to `Address::BOOT_ROM_START`.
   - Branch to `Address::BOOT_ROM_START` if `cdr == CdrCode::Jump`.
3. **Handling Execution at `BOOT_ROM_START` / Monitor Handler**:
   To prevent Cycle 25 from crashing on `DataType::Null` at `0o0777400002`:
   - Either provide an authentic monitor handler routine / dispatch hook in `bus.rs` / `HardwareManager` for standalone hardware mode that acknowledges the error code `0x84000400` and enters the FEP diagnostic monitor loop.
   - Or investigate if Cycle 20's `SetToCdrPushCar` / symbol lookup can find the expected boot parameters so that Cycle 21 does NOT take the error branch to `0o0777401735`.

---

## 6. Verification Artifacts

- Simulation script: `/home/pl/projects/ivory/.agents/explorer_v4_1/trace_experiment.rs`
- Stack trace script: `/home/pl/projects/ivory/.agents/explorer_v4_1/stack_trace.rs`
- Disassembly command:
  `nix develop --command cargo run --bin ivory-disasm -- -a 0o777400000 -n 10`
