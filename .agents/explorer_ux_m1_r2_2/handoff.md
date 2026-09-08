# Handoff Report: IFEP-Kernel Disassembly & Reset Entry Point Analysis

**Agent Profile:** `teamwork_preview_explorer` (`.agents/explorer_ux_m1_r2_2`)  
**Parent / Orchestrator:** `bf391ea3-ffb9-4ec1-8b42-2478354ff5d2` (`parent`)  
**Assignment:** Milestone 1 Iteration 2 — Disassembly & Code Path Analysis  
**Date:** 2026-09-08  
**Handoff Type:** Hard (Task Complete)  

---

## 1. Observation

### 1.1 Disassembly of `IFEP-Kernel` Words 17,950..17,970 (Mapped at `0o777507076`..`0o777507122`)
Disassembling `docs/reference/macivory/fep/IFEP-Kernel` via `ivory-disasm` and byte-level inspection:
- **Word 17,950 (`0o777507076`)**: `bytes=[0x84, 0x7e, 0x01, 0xf8, 0xae]`, `cdr=Next (0)`, `tag=0o01 (MonitorForward)`, `data=0x847ef8ae`.
- **Word 17,951 (`0o777507077`)**: `bytes=[0x02, 0x70, 0x01, 0x98, 0x30]`, `cdr=Next (0)`, `tag=0o01 (MonitorForward)`, `data=0x02709830`.
- **Word 17,952 (`0o777507100`)**: `bytes=[0x00, 0x26, 0xfc, 0x1b, 0xfe]`, `cdr=Jump (3)`, `tag=0o74 (PackedInstruction)`, `data=0x00261bfe`.
  - Even halfword: `raw=0x21bfe`, `opcode=0o206` (`op::TRUNCATE`), `mode=Immediate`, `offset=0xFE`.
  - Odd halfword: `raw=0x30009`, `opcode=0o300` (`op::ADD`), `mode=FP`, `offset=0x09`.
- **Word 17,953 (`0o777507101`)**: `bytes=[0x8d, 0x06, 0x01, 0xf8, 0x55]`, `cdr=Next (0)`, `tag=0o01 (MonitorForward)`, `data=0x8d06f855`.
- **Word 17,954 (`0o777507102`)**: `bytes=[0xdc, 0x05, 0x00, 0xf9, 0x18]`, `cdr=Next (0)`, `tag=0o00 (Null)`, `data=0xdc05f918`.
- **Word 17,955 (`0o777507103`)**: `bytes=[0x03, 0xe5, 0x3d, 0xf9, 0x18]`, `cdr=Next (0)`, `tag=0o75 (PackedInstruction)`, `data=0x03e5f918`.
  - Even halfword: `raw=0x1f918`, `opcode=0o176` (`op::ENTRY_REST_ACCEPTED`), `mode=LP`, `offset=0x18`.
  - Odd halfword: `raw=0x340f9`, `opcode=0o320` (`op::POP_INSTANCE_VARIABLE`), `mode=FP`, `offset=0xF9`.
- **Words 17,956..17,970**: Composed of function literals (`ElementForward`, `MonitorForward`, `HeaderForward`, `List`, `BigRatio`, `Null`, `Complex`), subsequent packed instructions (e.g. word 17,969: `TypeMember6 IMM[0x36]`), and call instructions (word 17,974: `CallCompiledOdd`).

### 1.2 Disassembly of `IFEP-Kernel` Words 36,410..36,430 (Mapped at `0o777553132`..`0o777553156`)
- **Words 36,410..36,415**: Data literals (`MonitorForward`, `SingleFloat`, `HeaderForward`, `MonitorForward`, `BigRatio`, `MonitorForward`).
- **Word 36,416 (`0o777553140`)**: `bytes=[0x02, 0x00, 0x09, 0xc0, 0x35]`, `cdr=Next (0)`, `tag=0o11 (SmallRatio)`, `data=0x0200c035`.
- **Words 36,417..36,424**: Data literals (`MonitorForward 0x1e4ff8ee`, `GenericFunction 0x0200ac3c`, `SmallRatio 0x027000f4`, `MonitorForward 0xec61f8ae`, `DoubleFloat 0x132bc435`, `Fixnum 0x06e000f4`, `MonitorForward 0x7563f8ae`, `DoubleFloat 0x132bc835`).
- **Word 36,425 (`0o777553151`)**: `bytes=[0x20, 0x36, 0xfd, 0x1b, 0xfe]`, `cdr=Jump (3)`, `tag=0o75 (PackedInstruction)`, `data=0x20361bfe`.
  - Even halfword: `raw=0x21bfe`, `opcode=0o206` (`op::TRUNCATE`), `mode=Immediate`, `offset=0xFE`.

### 1.3 Execution Outcomes When Stepping
1. **Stepping from `0o777507100` (Word 17,952)**:
   Fails at Cycle 0: `NumericTypeException: division operands must be Fixnum, got Null and Fixnum`.
2. **Stepping from `0o777553140` (Word 36,416)**:
   Pushes 8 constants to the stack on cycles 1..8, then on cycle 9 reaches word 36,425 (`Truncate IMM[0xfe]`) and fails: `NumericTypeException: division operands must be Fixnum, got DoubleFloat and Fixnum`.
3. **Stepping from `0o777507103` (Word 17,955)**:
   Executes `EntryRestAccepted LP[0x18]` cleanly with `Ok(false)`, advancing PC to `Address(0o777507103), Phase::Odd` (`PopInstanceVar FP[0xf9]`).

### 1.4 Genera 8.3 Specification for Compiled Functions
In `genera-original/sys.sct/sys/objects.lisp:283-293`, `sys/lcode.lisp:342-348, 810-856, 976-978`, and `gc/full-gc.lisp:1264-1302`:
- `(defstorage-size compiled-function)` is 3 words.
- A compiled function in memory consists of:
  - `CCA + 0` (Header word): Length and suffix size metadata.
  - `CCA + 1` (Function cell): Symbol or forward pointer.
  - `CCA + 2` (Debugging info): Arguments descriptor / variable map.
  - `CCA + 3` (First instruction): `EntryRestAccepted` or `EntryRestNotAccepted`.
- Standard Lisp pointers of type `DTP-COMPILED-FUNCTION` point to `CCA + 3`.
- In firmware PROMs (`solstice-device.prom`), the reset vector points to the base of the structure (`CCA + 0`).

---

## 2. Logic Chain

1. **Reset Address Calculation**:
   - In `solstice-device.prom`, the reset vector at `0o777400100` is `[COMPILED-FUNCTION cdr=Next] data=0x00f88e40`.
   - Per `DEVELOPER_GUIDE.md`, the lower 19 bits (`0x8e40` = 36,416) represent the word offset in Boot ROM space: `BOOT_ROM_START + 36,416 = 0o777507100`.
   - With `solstice-device.prom` taking words 0..18,463, address `0o777507100` corresponds to word index $36,416 - 18,464 = 17,952$ of `IFEP-Kernel`.

2. **Nature of Word 17,952 vs Word 17,955**:
   - Word 17,952 is the CCA metadata header (`CCA + 0`).
   - Word 17,953 is the function spec forward (`CCA + 1`).
   - Word 17,954 is the debug info (`CCA + 2`).
   - Word 17,955 is the entry instruction (`CCA + 3`).
   - Decoding the Even halfword of word 17,955 yields opcode `0o176` (`op::ENTRY_REST_ACCEPTED`), exactly matching Genera 8.3 function entry conventions.

3. **Nature of Word 36,416**:
   - Word 36,416 is not code; it is a table of non-instruction data literals (`SmallRatio`, `MonitorForward`, `GenericFunction`, `DoubleFloat`, `Fixnum`).
   - The worker's previous claim that stepping 8 cycles from `0o777553140` verified execution was an illusion: the CPU was merely executing `PushConstant` for 8 literal data words. When the data table ended and reached word 36,425 (`Truncate`), it crashed immediately.

4. **Hardware / Microcode Entry Semantics**:
   - Because `solstice-device.prom`'s reset vector points to the CCA base (`0o777507100`) rather than `CCA + 3`, the emulator CPU must advance $+3$ words upon encountering a `CompiledFunction` reset vector that points to a CCA structure, setting the initial PC to `0o777507103` (Phase Even).

---

## 3. Caveats

1. **MacIvory Contrast**: In MacIvory Mode 3, `Device-PROM`'s reset vector `0x00f8d13b` points to word 53,563 ($17,120 + 36,443$), which jumps into a bootstrap trampoline that pushes constants and halts at cycle 13. UX1200 uses authentic function structure execution starting at `EntryRestAccepted`.
2. **General Heuristic**: To preserve compatibility across standalone and coprocessor ROMs, `cpu.reset_with_bus` should check if the word at `target_addr + 3` has opcode `ENTRY_REST_ACCEPTED` or `ENTRY_REST_NOT_ACCEPTED` before applying the $+3$ adjustment.

---

## 4. Conclusion

1. **Word 17,952 IS a Compiled Code Addressor (CCA) Header**: It stores function size metadata and is not an executable instruction.
2. **Word 17,955 IS the Authentic Entry Instruction (`EntryRestAccepted`)**: It is located at `CCA + (defstorage-size compiled-function) = CCA + 3`.
3. **Word 36,416 is a DATA TABLE, NOT an Entry Point**: Stepping through it pushed 8 dummy constants before crashing on cycle 9.
4. **The Correct Entry PC for UX1200 is `0o777507103` (Phase Even)**: Stepping from `0o777507103` executes cleanly without exceptions.

### Recommended Action for Worker:
In `crates/xl1200-emu/src/cpu.rs` (`reset_with_bus`):
When a `CompiledFunction` reset vector points to a CCA base (where `target + 3` is `EntryRestAccepted` or `EntryRestNotAccepted`), set `self.state.pc = Pc::new(target_addr + 3, Phase::Even)`.

---

## 5. Verification Method

To independently verify all observations and conclusions in this report:

```bash
# 1. Inspect disassembly of words 17,950..17,970:
nix develop --command cargo run --bin ivory-disasm -- --rom docs/reference/macivory/fep/IFEP-Kernel -a 0o777443036 -n 25

# 2. Inspect disassembly of words 36,410..36,430:
nix develop --command cargo run --bin ivory-disasm -- --rom docs/reference/macivory/fep/IFEP-Kernel -a 0o777507072 -n 25

# 3. Verify clean execution of EntryRestAccepted at word 17,955 (0o777507103):
nix develop --command cargo test -p xl1200-emu --test ux1200_m1_challenger_tests -- challenge_stepping_from_function_entry_17955 --nocapture

# 4. Observe cycle 9 crash when executing from word 36,416 (0o777553140):
nix develop --command cargo run --bin xl1200-emu -- --ux1200 -s 10 -t --no-gui
```

### Invalidation Conditions
- If word 17,955 is not `EntryRestAccepted`.
- If word 36,416 can execute past cycle 10 without encountering `NumericTypeException`.
- If Genera 8.3 defines `(defstorage-size compiled-function)` as any number other than 3.
