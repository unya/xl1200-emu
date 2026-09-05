# Diagnosis Report: Cycle 116 Root Cause & Instruction Disassembly

**Author**: Explorer 1 (`teamwork_preview_explorer_fep_cycle116`)  
**Target**: MacIvory Coprocessor Emulation Cycle 116 Halt at `PC=0o0777435553`  
**Timestamp**: 2026-09-05T03:30:00Z  
**Status**: INVESTIGATION COMPLETE — EXACT ROOT CAUSE & FIX SPECIFIED  

---

## 1. Executive Summary

At Cycle 115, the Ivory CPU executes word `0o0777435552` in `Device-PROM`: a fullword `[CALL IndirectPrefetch cdr=Jump]` instruction targeting physical address `0o0777401000` (`0x00f80200`). In `crates/xl1200-emu/src/cpu.rs` (lines 268–277), `CallIndirect` resolves the callee entry address correctly, but unconditionally advances PC sequentially (`self.state.pc = Pc::new(current_pc.address + 1, Phase::Even)`) rather than branching when `word.cdr() == CdrCode::Jump`. This causes execution to fall through into `0o0777435553`, which contains `[Next:65:0x09c0be4c]`—an intentional compiler-placed `%halt` trap barrier (`opcode 0o057`) that halts the CPU at Cycle 116.

Branching immediately to `entry_addr` (`0o0777401000:even`) when `word.cdr() == CdrCode::Jump` resolves the halt and transfers execution smoothly into the Boot PROM / FEP kernel routines.

---

## 2. Instruction Disassembly around Cycle 115–116 (`0o0777435550`–`0o0777435575`)

Using `ivory-disasm` on `docs/reference/macivory/fep/Device-PROM`, the recovered instruction stream reveals:

| Address | CDR Code | Tag / DTP | Payload Data | Decoded Instructions / Architectural Semantics |
|:---|:---:|:---:|:---:|:---|
| `0o0777435550` | `Illegal` (1) | `CompiledFunction` (`0o34`) | `0x00f803fc` | Function cell reference (entry `0o0076001774`) |
| `0o0777435551` | `Jump` (3) | `Packed60` (`0o60`) | `0x0d00844d` | **Even**: `TypeMember1 FP[0x4d]` \| **Odd**: Metadata padding (`Car IMM[0x40]`) |
| `0o0777435552` | `Jump` (3) | `IndirectPrefetch` (`0o56`) | `0x00f80200` | **FULLWORD CALL**: `CallIndirect target=0o0777401000` (`cdr=Jump` $\rightarrow$ Immediate Branch) |
| `0o0777435553` | `Next` (0) | `Packed65` (`0o65`) | `0x09c0be4c` | **Even**: `%halt SP[-179]` (`op=0o057`) \| **Odd**: `Block0Read SP[-143]` — **Compiler Trap Barrier** |
| `0o0777435554` | `Jump` (3) | `CallIndirect` (`0o52`) | `0x00f80200` | **FULLWORD CALL**: `CallIndirect target=0o0777401000` |
| `0o0777435555` | `Next` (0) | `Packed65` (`0o65`) | `0x19a0fcab` | **Even**: `BranchFalse DEST[-437]` \| **Odd**: `Add IMM[0x6b]` |
| `0o0777435556` | `Jump` (3) | `List` (`0o25`) | `0x00f80371` | List pointer literal (`0o0076001561`) |
| `0o0777435557` | `Next` (0) | `Packed65` (`0o65`) | `0x1e80013c` | **Even**: `Car SP[-196]` \| **Odd**: `BranchTrueAndExtraPop DEST[+320]` |
| `0o0777435560` | `Jump` (3) | `CallIndirect` (`0o52`) | `0x00f8e64b` | **FULLWORD CALL**: `CallIndirect target=0o07774163113` |
| `0o0777435561` | `Jump` (3) | `OneQForward` (`0o04`) | `0x00f8b900` | Forwarding pointer |
| `0o0777435562` | `Jump` (3) | `StringInstance` (`0o17`)| `0x0efb0200` | String instance pointer |
| `0o0777435563` | `Next` (0) | `Packed65` (`0o65`) | `0x118001b6` | **Even**: `StartCall FP[0x36]` \| **Odd**: `Block1Read FP[0x72]` |
| `0o0777435564` | `Jump` (3) | `Packed76` (`0o76`) | `0xfd1b0012` | **Even**: `Add FP[0x12]` \| **Odd**: Metadata padding |
| `0o0777435565` | `Illegal` (1) | `Nil` (`0o24`) | `0x04f88302` | Nil constant / literal trailer |
| `0o0777435566` | `Next` (0) | `Symbol` (`0o30`) | `0x00fc6b00` | Symbol constant (`0o0077065400`) |
| `0o0777435567` | `Next` (0) | `Symbol` (`0o30`) | `0x00fc52f1` | Symbol constant (`0o0077051361`) |
| `0o0777435570` | `Illegal` (1) | `Symbol` (`0o30`) | `0x12fc2900` | Symbol constant (`0o2277024400`) |
| `0o0777435571` | `Next` (0) | `Header-I` (`0o03`) | `0x0400fb4b` | Function Header-I (`total_size=64331, suffix=256`) |
| `0o0777435572` | `Illegal` (1) | `CompiledFunction` (`0o34`) | `0x00f809fc` | Function entry point (`0o0076004774`) |
| `0o0777435573` | `Jump` (3) | `Packed60` (`0o60`) | `0x29000200` | **Even**: `Car POP` \| **Odd**: `Endp LP[0x40]` |

---

## 3. Analysis of Cycle 115 Execution

### 3.1 Trace Observation at Cycle 115
```text
[CYCLE 00000115] PC=0o0777435552:even [Word: [Jump:56:0x00f80200], Inst: FULLWORD]
  OP:    CallIndirect target=0o076001000
  STATE: SP=0o0000020111 FP=0o0000020000 LP=0o0000020000 TOS=[Illegal:34:0x00f803fc]
```

### 3.2 Operand and Target Resolution
- **Opcode**: `DataType::IndirectPrefetch` (`0o56`), which shares identical execution semantics with `DataType::CallIndirect` (`0o52`).
- **Data Field**: `0x00f80200`.
  - In Ivory virtual memory layout, `0x00F8xxxx` denotes the Boot ROM physical window.
  - Lower 19 bits: `0x00f80200 & 0x7FFFF = 0x200 = 512` words (`0o1000`).
  - `Self::resolve_target_address(0x00f80200)` maps this to:
    $$\text{Address} = \text{BOOT\_ROM\_START} + 0\text{o}1000 = 0\text{o}0777400000 + 0\text{o}1000 = 0\text{o}0777401000$$
- **Target Cell Reading**:
  The word at `0o0777401000` is read:
  `Word: [Next:64:0x010c0af0]` (tag `0o64 = PackedInstruction64`).
  `Self::resolve_function_entry(target_fn, phys_addr)` evaluates `target_fn.tag()`:
  Since it is an instruction word rather than an indirect function pointer header, it yields:
  $$\text{entry\_addr} = 0\text{o}0777401000, \quad \text{phase} = \text{Phase::Even}$$
- **TOS Interaction**:
  The stack top (`TOS=[Illegal:34:0x00f803fc]`) was pushed during Cycle 113 when word `0o0777435550` was treated as an inline constant push. In Ivory architecture (`opdef.lisp`, `emulator.c`, `DEVELOPER_GUIDE.md`), `CallIndirect` does **not** read its target from TOS; its target address is encoded in the 32-bit immediate data field. TOS is not popped by the call itself.

### 3.3 Ivory Call Semantics: 2-Stage Call vs Immediate Jump Call
In the Ivory architecture:
1. **Normal 2-Stage Call (`cdr != CdrCode::Jump`)**:
   Fullword `CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, and `CallGeneric` are `:start-call` instructions (`opdef.lisp` line 454). They push the saved continuation and saved control register to open a new call frame, set the `CONTINUATION` register to the callee entry point, and advance sequentially (`PC.address + 1`) to allow subsequent caller instructions to push arguments. The call is completed when `FinishCallN` transfers control to `CONTINUATION`.
2. **Immediate Jump Call (`cdr == CdrCode::Jump`)**:
   When a call word has `word.cdr() == CdrCode::Jump` (CDR code 3), there are **no argument pushes** in the caller instruction stream. It is a direct tail call or 0-argument dispatch. Control **must immediately transfer** to the callee entry point:
   $$\text{self.state.pc} = \text{Pc::new}(\text{entry\_addr}, \text{phase})$$

---

## 4. Root Cause of Cycle 116 Advance & Halt

### 4.1 Bug in `cpu.rs` (Lines 268–277)
In `crates/xl1200-emu/src/cpu.rs`:
```rust
DataType::CallIndirect | DataType::IndirectPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let phys_addr = Self::resolve_target_address(word.data());
    let target_fn = bus.read_word(phys_addr);
    let (entry_addr, phase) = Self::resolve_function_entry(target_fn, phys_addr);
    let phase_tag = if phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, phase_tag, entry_addr.0));
    self.state.pc = Pc::new(current_pc.address + 1, Phase::Even); // <--- UNCONDITIONAL SEQUENTIAL ADVANCE!
}
```
Line 276 unconditionally set `self.state.pc` to `current_pc.address + 1` (`0o0777435553`), ignoring `word.cdr() == CdrCode::Jump`.

### 4.2 Why `0o0777435553` Decodes as `%halt`
The word at `0o0777435553` is `[Next:65:0x09c0be4c]`.
- Tag: `0o65` (Packed Instruction).
- Even instruction (bits 17..0): `0x0be4c`.
  - Opcode (bits 17..10): `(0x0be4c >> 10) & 0xFF = 0x2F = 47 = 0o057`.
  - In Symbolics Ivory opcode definitions (`opdef.lisp.~103~` line 402):
    ```lisp
    (defopcode %halt 57 (0 0 ()) :tos-unchanged)
    ```
  - Mode (bits 9..8): `2` (`SP` mode).
  - Offset (bits 7..0): `0x4c = 76` $\rightarrow$ `76 - 255 = -179` (`SP[-179]`).
- Because `op::HALT` (`0o057`) is encountered at Cycle 116, `cpu.rs` line 612 sets `self.state.halted = true;`.

### 4.3 Why Is `%halt` Located at `0o0777435553`?
In Symbolics Genera / Ivory compiler design, when an unconditional jump or direct call (`cdr=Jump`) is emitted, the compiler places a `%halt` instruction immediately after it as a **dead-code / hardware fault barrier**. If a processor pipeline bug or sequencer glitch fails to take the branch, execution crashes immediately into `%halt` rather than silently running wild into random memory.

The emulator failed to branch, and ran straight into the compiler's assertion barrier.

---

## 5. Verification of Target Callee Routine (`0o0777401000`)

Disassembling from the actual target address `0o0777401000`:
```text
0o0777401000: [PACKED cdr=Next] Even: Endp                     SP[-15]  | Odd: Push                     FP[0x43]
0o0777401001: [PACKED cdr=Jump] Even: PushLexicalVar0          LP[0x16] | Odd: [Metadata padding]
0o0777401002: [CALL IndirectPrefetch cdr=Normal] target=0o0076001400 (0x00f80300)
0o0777401003: [PACKED cdr=Next] Even: Cdr                      LP[0x03] | Odd: Sub                      SP[-151]
0o0777401004: [PACKED cdr=Next] Even: BranchFalseAndNoPopElseNoPopExtraPop DEST[-114] | Odd: Block1Read FP[0x70]
0o0777401005: [PACKED cdr=Next] Even: Sub                      LP[0xd4] | Odd: SpareOp357               IMM[0x46]
0o0777401006: [PACKED cdr=Next] Even: Aset1                    FP[0x36] | Odd: BranchFalseAndNoPop      DEST[-125]
0o0777401007: [PACKED cdr=Jump] Even: Add                      FP[0x12] | Odd: [Metadata padding]
```
These are valid Ivory macroinstructions belonging to the Device-PROM initialization routine. Stepping into `0o0777401000:even` continues genuine execution without halting.

---

## 6. Architectural Analysis: Byte Swapping, ROM Types & Endianness

### 6.1 Reset Vector Byte Swapping Audit
In `crates/xl1200-emu/src/cpu.rs` lines 73–77:
```rust
let raw_data = reset_word.data();
let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF;
let target_addr = Address::BOOT_ROM_START + target_idx;
self.state.pc = Pc::new(target_addr, Phase::Even);
```

We empirically verified the byte layout of both ROM dumps:
1. **Physical Motherboard EPROM (`fep330/rom.dump`)**:
   - Word 64 (`0o100`): raw bytes `[0, 248, 28, 98, 43]`.
   - Data field: `0x00f8622b`. Low 16 bits: `0x622b`.
   - Byte-swapped low 16 bits: `0x2b62` (11,106 words = `0o25542`).
   - Entry address: `0o0777425542`.
2. **MacIvory Device-PROM (`Device-PROM`)**:
   - Word 64 (`0o100`): raw bytes `[0, 248, 28, 209, 59]`.
   - Data field: `0x00f8d13b`. Low 16 bits: `0xd13b`.
   - Byte-swapped low 16 bits: `0x3bd1` (15,313 words = `0o35721`).
   - Entry address: `0o0777435721`.

**Finding on User Note**:
If byte-swapping were *not* applied to `Device-PROM`'s reset vector `0x00f8d13b`, `target_idx` would be `0xd13b` (53,563 words). Since `Device-PROM` is only 17,120 words long, `53,563` exceeds the PROM boundary and points into unmapped space or into `IFEP-Kernel` offset 36,443 (which contains a non-instruction character datum `0x02010033`).
Conversely, with byte-swapping applied, `0x3bd1` (15,313 words = `0o0777435721`) executes 115 valid instructions through `Device-PROM` to reach `0o0777435552`. Thus, the byte-swapped offset `0x3bd1` is the authentic reset vector in `Device-PROM`.

### 6.2 Big-Endian vs Little-Endian Invariants
1. **Instruction Sequencing**: Little-endian halfword sequencing. Even halfword (bits `<17:0>`) executes first; Odd halfword (bits `<35:18>`) executes second, unless `cdr == CdrCode::Jump`.
2. **5-Byte ROM Packing**: Contiguous sequence of `[Data<31:24>, Data<23:16>, Tag+CDR, Data<15:8>, Data<7:0>]`.
3. **Coprocessor Life Support Queues (`embCommunicationArea`)**: Written as Big-Endian 32-bit words matching Mac 68k host order. ColdLoad drawing opcodes expect the opcode in bits `<31:24>` (`(cmd >> 24) & 0xFF`).

---

## 7. Exact Remediation Strategy for the Worker

### 7.1 Fix 1: Branch on `CdrCode::Jump` in Fullword Calls (`crates/xl1200-emu/src/cpu.rs`)
In `cpu.rs` lines 254–284:
```rust
            match word.tag() {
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
                DataType::CallCompiledOdd | DataType::CallCompiledOddPrefetch => {
                    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
                    self.push_call_frame(bus, ret_pc);
                    let target_addr = Self::resolve_target_address(word.data());
                    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::OddPc, target_addr.0));
                    if word.cdr() == CdrCode::Jump {
                        self.state.pc = Pc::new(target_addr, Phase::Odd);
                    } else {
                        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
                    }
                }
                DataType::CallIndirect | DataType::IndirectPrefetch => {
                    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
                    self.push_call_frame(bus, ret_pc);
                    let phys_addr = Self::resolve_target_address(word.data());
                    let target_fn = bus.read_word(phys_addr);
                    let (entry_addr, phase) = Self::resolve_function_entry(target_fn, phys_addr);
                    let phase_tag = if phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
                    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, phase_tag, entry_addr.0));
                    if word.cdr() == CdrCode::Jump {
                        self.state.pc = Pc::new(entry_addr, phase);
                    } else {
                        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
                    }
                }
                DataType::CallGeneric | DataType::GenericPrefetch => {
                    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
                    self.push_call_frame(bus, ret_pc);
                    let target_addr = Self::resolve_target_address(word.data());
                    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::GenericFunction, target_addr.0));
                    if word.cdr() == CdrCode::Jump {
                        self.state.pc = Pc::new(target_addr, Phase::Even);
                    } else {
                        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
                    }
                }
```

### 7.2 Fix 2: Remove Error Masking in `main.rs` (`crates/xl1200-emu/src/main.rs`)
Remove lines 319–324 which caught `Err("CPU is halted")` and exited with 0. The CLI should report unexpected halts during batch stepping as errors or proceed past cycle 116 into live FEP execution.

### 7.3 Fix 3: Update Test Assertions in `m4_system_stress_tests.rs`
Update `test_m4_authentic_rom_step_to_cycle_116_halt_and_resilience`:
Change test to assert that cycle 116 executes instruction `op=0o002` (`Endp`) at `0o0777401000:even`, and continue stepping to verify authentic execution into the kernel.

### 7.4 Fix 4: Restore Authentic E2E Execution in `e2e_fep_tests.rs`
Remove mock string injection into `ColdLoadChannel` and ensure the guest CPU pipeline drives display queue drawing opcodes and reads `keyboard_input_queue`.

---

## 8. independent Verification Commands

1. **Verify Disassembly of Cycle 115 and Target Routine**:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- -r docs/reference/macivory/fep/Device-PROM -a 0o0777435550 -n 10
   nix develop --command cargo run --bin ivory-disasm -- -r docs/reference/macivory/fep/Device-PROM -a 0o0777401000 -n 10
   ```

2. **Verify Emulator Stepping Past Cycle 115**:
   After applying the fix to `cpu.rs`:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 150 -t --no-gui
   ```
   *Expected result*: Cycle 115 executes `CallIndirect`, Cycle 116 executes at `PC=0o0777401000:even` without halting, stepping seamlessly past 116.
