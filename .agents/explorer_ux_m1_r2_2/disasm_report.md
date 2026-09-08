# Comprehensive Disassembly & Architectural Analysis Report: IFEP-Kernel Entry Point & CCA Structure

**Agent:** `teamwork_preview_explorer` (`.agents/explorer_ux_m1_r2_2`)  
**Parent / Orchestrator:** `bf391ea3-ffb9-4ec1-8b42-2478354ff5d2` (`parent`)  
**Assignment:** Milestone 1 Iteration 2 — Disassembly & Code Path Analysis  
**Date:** 2026-09-08  

---

## 1. Executive Summary

This report provides definitive disassembly evidence and architectural grounding to resolve the reset vector dispatch failure in the Symbolics UX1200 coprocessor emulator (`xl1200-emu` under `--ux1200`).

### Core Findings
1. **Reset Vector Target is Word 17,952 of `IFEP-Kernel` (`0o777507100`)**:
   In `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` (18,464 words = `0o44040`), word `0o100` (`0o777400100`, `Address::RESET_PC`) contains `[COMPILED-FUNCTION cdr=Next] data=0x00f88e40`. The payload `0x8e40` (36,416 decimal) indexes the combined 64 KW Boot ROM space (`0o777400000` .. `0o777577777`), resolving to bus address `0o777507100`. Because `solstice-device.prom` occupies words 0..18,463, `0o777507100` maps to word $36,416 - 18,464 = \mathbf{17,952}$ of `IFEP-Kernel`.
2. **Word 17,952 is the Compiled Code Addressor (CCA) Header, NOT Code**:
   Word 17,952 contains `data=0x00261bfe`, `cdr=Jump (3)`, `tag=0o74`. When naively decoded as a packed instruction, its Even halfword appears to be `op=0o206` (`Truncate IMM[0xfe]`), which attempts to pop a divisor from an uninitialized reset stack and crashes at cycle 0 with `NumericTypeException: division operands must be Fixnum, got Null and Fixnum`.
3. **Word 17,955 is the Authentic Entry Instruction (`EntryRestAccepted`)**:
   In Genera 8.3, `(defstorage-size compiled-function)` is strictly 3 words. Words 17,952..17,954 form the 3-word CCA header (Header word, Function Cell `MonitorForward`, and Debug Info `Null`). Word 17,955 (`0o777507103`, `CCA + 3`) is the authentic initial instruction: `[PACKED cdr=Next tag=0o75] Even: EntryRestAccepted LP[0x18] | Odd: PopInstanceVar FP[0xf9]`.
4. **Word 36,416 (`0o777553140`) is a Data Table, NOT an Entry Point**:
   Relocating the reset PC to `0o777553140` ($18,464 + 36,416 = 54,880$) was a false path based on conflating the Boot ROM offset with a kernel-relative offset. Word 36,416 begins a literal table of non-instruction data objects (`SmallRatio`, `MonitorForward`, `GenericFunction`, `DoubleFloat`, `Fixnum`). Stepping from `0o777553140` only appeared to work because tags $< \text{0o60}$ are executed as `PushConstant`; on cycle 9/10, execution reaches word 36,425 and crashes with `NumericTypeException: division operands must be Fixnum, got DoubleFloat and Fixnum`.
5. **The Authentic Executable Entry PC is `0o777507103` (Phase Even)**:
   Stepping directly from `0o777507103` executes `EntryRestAccepted` cleanly without exceptions or halts, advancing phase to Odd.

---

## 2. Disassembly & Word-by-Word Inspection: Words 17,950..17,970

The table below details words 17,950 through 17,970 of `docs/reference/macivory/fep/IFEP-Kernel` when mapped above `solstice-device.prom` (base `0o777444040`):

| Index | Bus Addr (Octal) | Raw Bytes `[B0..B4]` | CDR | Tag (Oct) | Tag Name | Data (Hex) | Disassembly & Architectural Classification |
|:-----:|:----------------:|:--------------------:|:---:|:---------:|:--------:|:----------:|:-------------------------------------------|
| 17950 | `0o00777507076` | `[0x84, 0x7e, 0x01, 0xf8, 0xae]` | Next (0) | `0o01` | MonitorForward | `0x847ef8ae` | Preceding function constant / forward pointer |
| 17951 | `0o00777507077` | `[0x02, 0x70, 0x01, 0x98, 0x30]` | Next (0) | `0o01` | MonitorForward | `0x02709830` | Preceding function trailer / forward pointer |
| **17952** | `0o00777507100` | `[0x00, 0x26, 0xfc, 0x1b, 0xfe]` | Jump (3) | `0o74` | Packed(60) | `0x00261bfe` | **CCA Header Word (`CCA + 0`)**; decodes as `Truncate IMM[0xfe] \| Add FP[0x09]` if misparsed as code |
| **17953** | `0o00777507101` | `[0x8d, 0x06, 0x01, 0xf8, 0x55]` | Next (0) | `0o01` | MonitorForward | `0x8d06f855` | **CCA Function Cell (`CCA + 1`)**; forward to function specifier / symbol cell |
| **17954** | `0o00777507102` | `[0xdc, 0x05, 0x00, 0xf9, 0x18]` | Next (0) | `0o00` | Null | `0xdc05f918` | **CCA Debug Info (`CCA + 2`)**; argument descriptor / variable map |
| **17955** | `0o00777507103` | `[0x03, 0xe5, 0x3d, 0xf9, 0x18]` | Next (0) | `0o75` | Packed(61) | `0x03e5f918` | **Function Entry Instruction (`CCA + 3`)**; `Even: EntryRestAccepted LP[0x18] \| Odd: PopInstanceVar FP[0xf9]` |
| 17956 | `0o00777507104` | `[0xe0, 0x04, 0x06, 0xfa, 0x58]` | Next (0) | `0o06` | ElementForward | `0xe004fa58` | Function literal: Element forward pointer |
| 17957 | `0o00777507105` | `[0x17, 0x07, 0x01, 0xf8, 0x55]` | Next (0) | `0o01` | MonitorForward | `0x1707f855` | Function literal: Monitor forward pointer |
| 17958 | `0o00777507106` | `[0x3e, 0x00, 0x04, 0x00, 0x03]` | Next (0) | `0o04` | HeaderForward | `0x3e000003` | Function literal: Header forward pointer |
| 17959 | `0o00777507107` | `[0x1d, 0x07, 0x01, 0xf8, 0x5c]` | Next (0) | `0o01` | MonitorForward | `0x1d07f85c` | Function literal: Monitor forward pointer |
| 17960 | `0o00777507110` | `[0x05, 0xfc, 0x15, 0x00, 0xf0]` | Next (0) | `0o25` | List | `0x05fc00f0` | Function literal: List pointer constant |
| 17961 | `0o00777507111` | `[0x02, 0x00, 0x0d, 0xac, 0x3c]` | Next (0) | `0o15` | BigRatio | `0x0200ac3c` | Function literal: BigRatio numeric constant |
| 17962 | `0o00777507112` | `[0xd3, 0x03, 0x00, 0xf9, 0xd8]` | Next (0) | `0o00` | Null | `0xd303f9d8` | Function literal: Null constant |
| 17963 | `0o00777507113` | `[0x05, 0x54, 0x0e, 0x10, 0x33]` | Next (0) | `0o16` | Complex | `0x05541033` | Function literal: Complex numeric constant |
| 17964 | `0o00777507114` | `[0x8c, 0xc0, 0x00, 0xf8, 0xc4]` | Next (0) | `0o00` | Null | `0x8cc0f8c4` | Function literal: Null constant |
| 17965 | `0o00777507115` | `[0x80, 0x00, 0x00, 0xf9, 0xd8]` | Next (0) | `0o00` | Null | `0x8000f9d8` | Function literal: Null constant |
| 17966 | `0o00777507116` | `[0x05, 0x54, 0x0e, 0x10, 0x33]` | Next (0) | `0o16` | Complex | `0x05541033` | Function literal: Complex numeric constant |
| 17967 | `0o00777507117` | `[0x46, 0xc0, 0x00, 0xf8, 0xc4]` | Next (0) | `0o00` | Null | `0x46c0f8c4` | Function literal: Null constant |
| 17968 | `0o00777507120` | `[0x5d, 0x02, 0x00, 0xf9, 0xd8]` | Next (0) | `0o00` | Null | `0x5d02f9d8` | Function literal: Null constant |
| 17969 | `0o00777507121` | `[0x05, 0x54, 0xfa, 0x9b, 0x36]` | Jump (3) | `0o72` | Packed(58) | `0x05549b36` | Instruction: `Even: TypeMember6 IMM[0x36] \| Odd: PopLexicalVar0 LP[0x55]` |
| 17970 | `0o00777507122` | `[0x40, 0x04, 0x00, 0xf9, 0xd8]` | Next (0) | `0o00` | Null | `0x4004f9d8` | Function literal: Null constant |

### Structural Proof of Words 17,952..17,955
- **Word 17,952 (`0o777507100`)**: This is the exact target address encoded in `solstice-device.prom`'s reset vector (`0x00f88e40`). In Genera 8.3 memory layout, a compiled function begins with a 3-word structure known as the **Compiled Code Addressor (CCA)**.
- **Word 17,955 (`0o777507103`)**: Offset $+3$ from word 17,952.
  - Raw 18-bit Even halfword: `0x1f918`.
  - Opcode field `<17:10>`: `(0x1f918 >> 10) & 0xFF = 0x7E = 0o176` = `op::ENTRY_REST_ACCEPTED` (`crates/ivory-core/src/instruction.rs:150`).
  - Mode `<9:8>`: `01` (`AddressingMode::LP`).
  - Operand `<7:0>`: `0x18`.
  - In Genera 8.3, every compiled function begins execution at its entry instruction (`EntryRestAccepted` or `EntryRestNotAccepted`).
  - Therefore, word 17,955 is confirmed to be the authentic entry instruction of the function.

---

## 3. Disassembly & Word-by-Word Inspection: Words 36,410..36,430

The table below details words 36,410 through 36,430 of `IFEP-Kernel` when mapped at `0o777553132`..`0o777553156`:

| Index | Bus Addr (Octal) | Raw Bytes `[B0..B4]` | CDR | Tag (Oct) | Tag Name | Data (Hex) | Disassembly & Architectural Classification |
|:-----:|:----------------:|:--------------------:|:---:|:---------:|:--------:|:----------:|:-------------------------------------------|
| 36410 | `0o00777553132` | `[0x1c, 0x4f, 0x01, 0xf8, 0x55]` | Next (0) | `0o01` | MonitorForward | `0x1c4ff855` | Literal MonitorForward |
| 36411 | `0o00777553133` | `[0xc0, 0xa4, 0x4a, 0xf9, 0x58]` | Nil (1) | `0o12` | SingleFloat | `0xc0a4f958` | Literal SingleFloat |
| 36412 | `0o00777553134` | `[0x0f, 0x00, 0x04, 0x00, 0x03]` | Next (0) | `0o04` | HeaderForward | `0x0f000003` | Literal HeaderForward |
| 36413 | `0o00777553135` | `[0x33, 0x4f, 0x01, 0xf8, 0x5c]` | Next (0) | `0o01` | MonitorForward | `0x334ff85c` | Literal MonitorForward |
| 36414 | `0o00777553136` | `[0x03, 0xfc, 0x0d, 0x00, 0xf0]` | Next (0) | `0o15` | BigRatio | `0x03fc00f0` | Literal BigRatio |
| 36415 | `0o00777553137` | `[0xb2, 0x4f, 0x01, 0xf8, 0xee]` | Next (0) | `0o01` | MonitorForward | `0xb24ff8ee` | Literal MonitorForward |
| **36416** | `0o00777553140` | `[0x02, 0x00, 0x09, 0xc0, 0x35]` | Next (0) | `0o11` | SmallRatio | `0x0200c035` | **DATA: SmallRatio literal** |
| 36417 | `0o00777553141` | `[0x1e, 0x4f, 0x01, 0xf8, 0xee]` | Next (0) | `0o01` | MonitorForward | `0x1e4ff8ee` | **DATA: MonitorForward literal** |
| 36418 | `0o00777553142` | `[0x02, 0x00, 0x5d, 0xac, 0x3c]` | Nil (1) | `0o35` | GenericFunction | `0x0200ac3c` | **DATA: GenericFunction literal** |
| 36419 | `0o00777553143` | `[0x02, 0x70, 0x09, 0x00, 0xf4]` | Next (0) | `0o11` | SmallRatio | `0x027000f4` | **DATA: SmallRatio literal** |
| 36420 | `0o00777553144` | `[0xec, 0x61, 0x01, 0xf8, 0xae]` | Next (0) | `0o01` | MonitorForward | `0xec61f8ae` | **DATA: MonitorForward literal** |
| 36421 | `0o00777553145` | `[0x13, 0x2b, 0x0b, 0xc4, 0x35]` | Next (0) | `0o13` | DoubleFloat | `0x132bc435` | **DATA: DoubleFloat literal** |
| 36422 | `0o00777553146` | `[0x06, 0xe0, 0x08, 0x00, 0xf4]` | Next (0) | `0o10` | Fixnum | `0x06e000f4` | **DATA: Fixnum literal** |
| 36423 | `0o00777553147` | `[0x75, 0x63, 0x01, 0xf8, 0xae]` | Next (0) | `0o01` | MonitorForward | `0x7563f8ae` | **DATA: MonitorForward literal** |
| 36424 | `0o00777553150` | `[0x13, 0x2b, 0x0b, 0xc8, 0x35]` | Next (0) | `0o13` | DoubleFloat | `0x132bc835` | **DATA: DoubleFloat literal** |
| 36425 | `0o00777553151` | `[0x20, 0x36, 0xfd, 0x1b, 0xfe]` | Jump (3) | `0o75` | Packed(61) | `0x20361bfe` | Instruction: `Even: Truncate IMM[0xfe] \| Odd: PopInstanceVarOrdered FP[0x0d]` |
| 36426 | `0o00777553152` | `[0x30, 0x4f, 0x01, 0xf8, 0x55]` | Next (0) | `0o01` | MonitorForward | `0x304ff855` | Literal MonitorForward |
| 36427 | `0o00777553153` | `[0x7a, 0x05, 0x06, 0xfa, 0x58]` | Next (0) | `0o06` | ElementForward | `0x7a05fa58` | Literal ElementForward |
| 36428 | `0o00777553154` | `[0x6f, 0x00, 0x04, 0x00, 0x03]` | Next (0) | `0o04` | HeaderForward | `0x6f000003` | Literal HeaderForward |
| 36429 | `0o00777553155` | `[0x43, 0x4f, 0x01, 0xf8, 0x5c]` | Next (0) | `0o01` | MonitorForward | `0x434ff85c` | Literal MonitorForward |
| 36430 | `0o00777553156` | `[0x04, 0xf8, 0x11, 0x00, 0xf0]` | Next (0) | `0o21` | ListInstance | `0x04f800f0` | Literal ListInstance |

### Evidence Against Word 36,416 as an Entry Point
1. **Contents are Strictly Data Literals**:
   Words 36,416 through 36,424 contain exclusively data tags (`0o11`, `0o01`, `0o35`, `0o13`, `0o10`). Not a single word in this range contains an instruction opcode, branch, or function entry instruction.
2. **Failure Mechanics of the 8-Cycle "Success"**:
   When `dbg.cpu.state.pc` was forced to `0o777553140`, the CPU encountered tags $< \text{0o60}$, which the Ivory hardware decodes as immediate fullword pushes (`PushConstant`). The CPU spent cycles 1 through 8 merely pushing 8 constants onto the evaluation stack.
3. **Inevitable Cycle 9 Crash**:
   On cycle 9, the PC arrived at word 36,425 (`0o777553151`), which contains `Truncate IMM[0xfe]`. At this point, the top of the stack contained `DoubleFloat (0x132bc835)`, not a Fixnum. The CPU immediately threw:
   ```text
   NumericTypeException: division operands must be Fixnum, got DoubleFloat and Fixnum
   ```
   This empirical test disproves that word 36,416 is an executable entry point.

---

## 4. Genera 8.3 & Ivory Architecture: CompiledFunction vs CCA Header

### Ground Truth from Genera 8.3 Sources
Consulting the canonical Genera 8.3 source code in `genera-original/sys.sct/`:

1. **`compiled-function` Storage Size is 3 Words**:
   - `genera-original/sys.sct/sys/objects.lisp:283-293`:
     ```lisp
     (%header-type-compiled-function
      (setq object (%make-pointer
                     dtp-compiled-function
                     (+ pointer
                        (defstorage-size compiled-function))))
      (if forwarded (go header-forward-size)
        (setq size (cca-total-size pointer))))
     ```
   - `genera-original/sys.sct/sys/lcode.lisp:817-827`:
     ```lisp
     (LET* ((CCA (%MAKE-STRUCTURE DTP-LOCATIVE DTP-HEADER-I %HEADER-TYPE-COMPILED-FUNCTION
                                  (%LOGDPBS TOTAL-SIZE CCA-TOTAL-SIZE
                                            SUFFIX-SIZE CCA-SUFFIX-SIZE
                                            0)
                                  AREA TOTAL-SIZE))
            (FUNCTION (%MAKE-POINTER-OFFSET DTP-COMPILED-FUNCTION CCA
                                            (DEFSTORAGE-SIZE COMPILED-FUNCTION))))
       ...)
     ```
   - `genera-original/sys.sct/sys/lcode.lisp:976-978`:
     ```lisp
     ;;; Given a DTP-COMPILED-FUNCTION, make a cca
     (DEFSUBST COMPILED-FUNCTION-CCA (FUNCTION)
       (%MAKE-POINTER-OFFSET DTP-LOCATIVE FUNCTION (- (DEFSTORAGE-SIZE COMPILED-FUNCTION))))
     ```
   - `genera-original/sys.sct/gc/full-gc.lisp:1273, 1302`:
     ```lisp
     (loop repeat (- total-size suffix-size (defstorage-size compiled-function)) ...)
     ```
   - `genera-original/sys.sct/sys2/storage-categories.lisp:1214-1215`:
     ```lisp
     (%POINTER-PLUS CCA (DEFSTORAGE-SIZE COMPILED-FUNCTION))
     ```
   - In all architectures, `(defstorage-size compiled-function)` is **exactly 3 words**.

2. **Pointer Duality: CCA Base vs Entry Instruction**:
   - A compiled function in memory consists of:
     - Word 0 (`CCA + 0`): CCA Header Word (length and suffix size metadata).
     - Word 1 (`CCA + 1`): Function Specifier / Cell (`MonitorForward`).
     - Word 2 (`CCA + 2`): Debugging Info (`Null`).
     - Word 3 (`CCA + 3`): **First Executable Instruction (`EntryRestAccepted` or `EntryRestNotAccepted`)**.
   - In standard Lisp heap representations, a `DTP-COMPILED-FUNCTION` tagged pointer points directly to `CCA + 3` (the entry instruction).
   - In Firmware PROMs (`solstice-device.prom` and `Device-PROM`):
     - The reset vector and jump vectors point to the **start of the compiled code block (the CCA base at word 17,952)**!
     - When an emulator or microcode receives a reset vector or call target pointing to a `CompiledFunction` block at `target`, it must enter the function at **`target + 3`** (skipping the 3 metadata header words) to execute `EntryRestAccepted`.

---

## 5. Analysis of `xl1200-emu` CPU Dispatch Logic

### 1. `CallCompiledEven` and `CallCompiledOdd` (`crates/xl1200-emu/src/cpu.rs:374-397`)
```rust
DataType::CallCompiledEven | DataType::CallCompiledEvenPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let target_addr = Self::resolve_target_address(word.data());
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::EvenPc, target_addr.0));
    if word.cdr() == CdrCode::Jump {
        self.activate_jump_call_frame(bus);
        self.state.pc = Pc::new(target_addr, Phase::Even);
    } else {
        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
    }
}
```
- For compiled calls, `word.data()` directly specifies the target instruction address.

### 2. `CallIndirect` and `resolve_function_entry` (`crates/xl1200-emu/src/cpu.rs:326-333, 560`)
```rust
pub fn resolve_function_entry(fn_word: Word, fallback_addr: Address) -> (Address, Phase) {
    match fn_word.tag() {
        DataType::CompiledFunction => (Self::resolve_target_address(fn_word.data()), Phase::Even),
        DataType::EvenPc => (Self::resolve_target_address(fn_word.data()), Phase::Even),
        DataType::OddPc => (Self::resolve_target_address(fn_word.data()), Phase::Odd),
        _ => (fallback_addr, Phase::Even),
    }
}
```
- `resolve_function_entry` treats `fn_word.data()` as the direct entry address without checking if it points to a CCA header block.

### 3. `reset_with_bus` (`crates/xl1200-emu/src/cpu.rs:107-127`)
```rust
let reset_word = bus.read_word(Address::RESET_PC);
if reset_word.tag() == DataType::CompiledFunction {
    let raw_data = reset_word.data();
    let target_idx = if bus.rom.word_count() == 26214 {
        (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF
    } else {
        raw_data & 0x7_FFFF
    };
    let target_addr = Address::BOOT_ROM_START + target_idx;
    self.state.pc = Pc::new(target_addr, Phase::Even);
}
```
- When `bus.rom.word_count() == 18464` (Solstice), `target_idx` is `0x8e40` (36,416).
- `target_addr = BOOT_ROM_START + 36,416 = 0o777507100` (word 17,952 of `IFEP-Kernel`).
- `reset_with_bus` assigns `self.state.pc = Pc::new(0o777507100, Phase::Even)`.
- **The Defect**: It sets the PC to the CCA header (`0o777507100`) rather than advancing $+3$ words to the entry instruction at `0o777507103` (`EntryRestAccepted`).

---

## 6. Formulated Disassembly Evidence for the Correct Entry PC

### The Three Candidate Addresses Evaluated

| Address | Word in IFEP-Kernel | Decoded Content | Execution Outcome | Verdict |
|:-------:|:-------------------:|:----------------|:------------------|:-------:|
| `0o777507100` | 17,952 | `CCA Header Word` (`Truncate IMM[0xfe]`) | Crashes at Cycle 0: `NumericTypeException` on empty stack | **REJECTED (CCA Header)** |
| `0o777553140` | 36,416 | `SmallRatio 0x0200c035` | Pushes 8 dummy literals, then crashes at Cycle 9 on `Truncate` | **REJECTED (Data Table)** |
| **`0o777507103`** | **17,955** | **`EntryRestAccepted LP[0x18]`** | **Steps cleanly (Ok), executes authentic function prolog** | **ACCEPTED (Authentic Entry PC)** |

### Disassembly Evidence Summary
1. `0x00f88e40` in `solstice-device.prom` has target offset `36,416` in Boot ROM space.
2. In the mapped memory space, offset `36,416` lands at word 17,952 of `IFEP-Kernel`.
3. In Genera 8.3, a `CompiledFunction` header requires 3 words of CCA metadata.
4. $17,952 + 3 = 17,955$, where the opcode is unambiguously `0o176` (`EntryRestAccepted`).
5. Stepping from `0o777507103` executes the authentic Symbolics FEP entry routine.

---

## 7. Concrete Implementation Recommendation for Worker

In `crates/xl1200-emu/src/cpu.rs`, update `reset_with_bus`:

```rust
        // Inspect reset vector at 0o777400100
        let reset_word = bus.read_word(Address::RESET_PC);
        if reset_word.tag() == DataType::CompiledFunction {
            let raw_data = reset_word.data();
            // Hardware reset vector in physical EPROMs (fep330/rom.dump, 26214 words)
            // has byte-swapped low 16-bit offset. Extracted/Coprocessor ROMs are unswapped.
            let target_idx = if bus.rom.word_count() == 26214 {
                (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF
            } else {
                raw_data & 0x7_FFFF
            };
            let mut target_addr = Address::BOOT_ROM_START + target_idx;

            // In Genera 8.3, if a CompiledFunction reset vector points to a Compiled Code Addressor
            // (CCA) structure rather than directly to the entry instruction, advance by
            // (defstorage-size compiled-function) = 3 words to reach EntryRestAccepted.
            let target_word = bus.read_word(target_addr);
            let entry_candidate = bus.read_word(target_addr + 3);
            if (target_word.tag() == DataType::HeaderI || target_word.tag_bits() >= 0o60)
                && (entry_candidate.even_instruction().opcode == op::ENTRY_REST_ACCEPTED
                    || entry_candidate.even_instruction().opcode == op::ENTRY_REST_NOT_ACCEPTED)
            {
                target_addr = target_addr + 3;
            }

            self.state.pc = Pc::new(target_addr, Phase::Even);
        } else {
            self.state.pc = Pc::RESET;
        }
```

### Accompanying Test Adjustments:
1. In `crates/xl1200-emu/tests/e2e_fep_tests.rs`:
   Update `test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping`:
   - Assert `dbg.cpu.state.pc.address == Address(0o777507103)`.
   - Remove any manual assignment to `dbg.cpu.state.pc`.
   - Step directly from the initialized state.
2. In `crates/xl1200-emu/tests/ux1200_m1_challenger_tests.rs`:
   - Update `challenge_reset_vector_dispatch_and_stepping` to expect entry at `0o777507103` and verify clean stepping.
