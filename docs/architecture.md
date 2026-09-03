# Symbolics XL1200 / Ivory Architecture & Reverse Engineering

## Overview

The Symbolics XL1200 is a dedicated Lisp machine workstation built around the **Symbolics Ivory processor** (a 40-bit tagged architecture VLSI CPU). This project aims to implement a cycle-accurate hardware-level emulator capable of running unmodified Symbolics XL1200 machine software, including booting directly from physical Front End Processor (FEP) boot PROMs.

Unlike OpenGenera's VLM (Virtual Lisp Machine), which executes under Linux/Tru64 Alpha using host-level virtual memory mapping and bypassing PROM initialization, this emulator models the true hardware memory bus, FEP boot ROMs, and hardware reset sequence.

---

## 40-Bit Tagged Word Architecture

Every storage word in Ivory memory is 40 bits wide:

```text
+-------------------+-----------------+----------------------------------------+
| CDR Code (2 bits) | Tag / DTP (6b)  | Data / Address / Immediate (32 bits)   |
|     <39:38>       |     <37:32>     |                 <31:0>                 |
+-------------------+-----------------+----------------------------------------+
```

### CDR Codes
Used for CDR-coding optimization in Lisp cons cells and instruction sequencing:
- `0` (`CDR-NEXT`): CDR is in the adjacent memory word.
- `1` (`CDR-ILLEGAL`): Illegal in normal list structure.
- `2` (`CDR-NORMAL`): Normal full pointer to CDR follows.
- `3` (`CDR-JUMP` / `CDR-NIL`): End of list or CDR pointer elsewhere.

### Data Types (DTP)
The 6-bit tag indicates the runtime Lisp type or system marker (values in octal):
- `0o00`: `Null`
- `0o10`: `Fixnum` (32-bit signed integer)
- `0o24`: `NIL`
- `0o25`: `List`
- `0o30`: `Symbol`
- `0o34`: `CompiledFunction`
- `0o40`: `PhysicalAddress`
- `0o46`: `EvenPC`
- `0o47`: `OddPC`
- `0o50..=0o57`: Full-word function calling instructions (`CallCompiledEven`, `CallIndirect`, etc.)
- `0o60..=0o77`: Packed half-word instruction streams (`PackedInstruction`)

---

## Packed Instruction Format

Ivory instructions can be packed two per 40-bit word (halfword instructions):
- **Even instruction** (18 bits): Bits `<17:0>` of the 32-bit data field.
- **Odd instruction** (18 bits): Formed by combining `<Tag[3:0]>` (4 bits) with bits `<31:18>` (14 bits) of the data field.
- **Opcode**: High 10 bits of the 18-bit instruction (`<17:8>`).
- **Operand**: Low 8 bits (`<7:0>`), determining addressing mode (FP, LP, SP, Immediate, Pop) and offset.

---

## Physical Memory Map & Reset Sequence

| Octal Address Range | Decimal / Size | Description |
|---|---|---|
| `000000000` - `000777777` | 256K words | FEP code, data, and stacks |
| `001000000` - `001007777` | 4K words | Ivory CPU Trap & Exception Vectors |
| `001011000` - `001011004` | 5 words | FEP Communication Area |
| `777400000` - `777577777` | 64K words (128 KB) | **Boot ROM (FEP PROM)** |
| **`777400100`** | **1 word** | **Hardware Reset / Init Vector (PC)** |

### Reset & Init Sequence
Upon hardware reset / cold power-on:
1. Ivory CPU initializes internal registers.
2. Program Counter (PC) is loaded with address **`0o777400100`** (Even phase).
3. Instruction fetch starts directly from the boot ROM mapping at `0o777400100`.

---

## Detailed Architectural Specifications

For comprehensive subsystem references extracted and analyzed from the official Symbolics technical specifications:
- **[Architecture & Developer Master Guide (`docs/DEVELOPER_GUIDE.md`)](file:///home/pl/projects/ivory/docs/DEVELOPER_GUIDE.md)**: Authoritative developer master guide, instruction stream invariants, hardware quirks, and codebase navigation.
- [Internal Hardware Registers (`docs/internal-registers.md`)](file:///home/pl/projects/ivory/docs/internal-registers.md): Complete 80+ register map, control register bitfields, BARs, and GC oldspace registers.
- [Paging & Memory Architecture (`docs/paging-system.md`)](file:///home/pl/projects/ivory/docs/paging-system.md): 4 GW address space, 256-word page mapping, Page Hash Table (PHT) structure, hashbox algorithm, and hardware vs. VLM differences.
- [Macroinstruction Set Lexicon (`docs/instruction-set-lexicon.md`)](file:///home/pl/projects/ivory/docs/instruction-set-lexicon.md): Full categorization of all Ivory instructions, opcodes, addressing modes, and stack semantics.
- [Traps & Exception Handling (`docs/traps-and-exceptions.md`)](file:///home/pl/projects/ivory/docs/traps-and-exceptions.md): 512-entry trap vector layout, Pre/Post trap sequences, Extra Stack, memory faults, and sequence breaks.
- [Function Calling, Message Passing & Stack Groups (`docs/function-calling-and-stacks.md`)](file:///home/pl/projects/ivory/docs/function-calling-and-stacks.md): 4-stack model, control frames, argument matchup, shallow binding stack, Flavors message dispatch, and stack groups.
- [FEP Boot ROM Netboot & Driver Analysis (`docs/fep-netboot-analysis.md`)](file:///home/pl/projects/ivory/docs/fep-netboot-analysis.md): Exhaustive audit of FEP 3.30 & 3.20 boot PROMs, Two-Stage FEP architecture, and netboot implementation in `loaders.flod`.
- [Genera Distribution Media & Disk Architecture (`docs/genera-distribution-media.md`)](file:///home/pl/projects/ivory/docs/genera-distribution-media.md): Master catalog of Genera 8.3 CD-ROM (P.N. 995854), OpenGenera 2.0 / 8.5 archives, recovered MacIvory C bootloader sources, and 1280-byte sector disk specifications.
- [MacIvory FEP vs. XL1200 FEP 3.30 (`docs/macivory-vs-xl1200-fep.md`)](file:///home/pl/projects/ivory/docs/macivory-vs-xl1200-fep.md): Structural comparison of `Device-PROM` and `IFEP-Kernel` vs `FEP 3.30`, driver hierarchy diff, and dual-mode emulator architecture.

