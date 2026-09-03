# Ivory Architecture Revisions: Hardware (XL1200) vs VLM (Rev 5)

## Overview

A critical requirement in reverse engineering and emulating the **Symbolics XL1200** is distinguishing between physical Ivory hardware implementations and OpenGenera's **Virtual Lisp Machine (VLM)**.

While the macroinstruction set is broadly identical between hardware Ivory and VLM, the underlying memory architecture, page sizes, and boot processes differ substantially.

---

## Comparison Matrix

| Architectural Feature | Physical Ivory (XL1200 / Rev 0-4) | OpenGenera VLM (Ivory Rev 5) |
|---|---|---|
| **Paging Page Size** | **256 words / page** (8-bit page offset: bits `<7:0>`) | **8,192 words / page** (adapted to host OS pages: DEC Alpha / x86_64) |
| **Virtual Page Number (VPN)** | Bits `<26:8>` | Bits `<26:13>` |
| **Paging Mechanism** | Hardware PHT (Page Hash Table) microcode lookup & hardware map cache | Host `mmap` / `mprotect` and host OS virtual memory management |
| **Boot Mechanism** | Physical FEP boot ROMs (`115988` + `115989`) mapped at `0o777400000` - `0o777577777` | Direct `.vlmf` world file load by Unix host executable (`vlm`) |
| **CPU Reset Vector** | Octal **`777400100`** (Even phase) | Host sets up stack/registers and jumps directly into Genera world entry point |
| **FEP (Front End Processor)** | Separate 68k/hardware FEP with communication area at `0o001011000` | Unix host daemon / life-support threads |

---

## Instruction Set Compatibility

The instruction set definitions recovered from `linux-vlm/translator/xtranslat.lisp` and `linux-vlm/alpha-emulator/` match the Ivory hardware architecture specification:

- **Word Format**: 40-bit tagged word (2-bit CDR, 6-bit Tag, 32-bit Data).
- **Packed Halfwords**: 18 bits per instruction (10-bit opcode + 8-bit operand / addressing mode).
- **Opcode Map**:
  - `#o000` - `#o002`: `Car`, `Cdr`, `Endp`
  - `#o003` - `#o004`: `Setup1DArray`, `SetupForce1DArray`
  - `#o005` - `#o007`: `BindLocative`, `RestoreBindingStack`, `Ephemeralp`
  - `#o010` - `#o013`: `StartCall`, `Jump`, `Tag`, `Dereference`
  - `#o020` - `#o027`: `PushLexicalVarN`
  - `#o030` - `#o033`: `Block0Write` .. `Block3Write`
  - `#o034` - `#o036`: `Zerop`, `Minusp`, `Plusp`
  - `#o040` - `#o047`: `TypeMember`
  - `#o060` - `#o077`: Conditional Branches (`BranchTrue`, `BranchFalse`, and variants)
  - `#o0100`: `Push`
  - `#o0104`: `ReturnMultiple`
  - `#o0105`: `ReturnKludge`
  - `#o0115`: `ReturnSingle`
  - `#o0116` - `#o0117`: `MemoryRead`
  - `#o0120` - `#o0133`: `BlockRead` variants
  - `#o0134` - `#o0136`: `FinishCall` variants
  - `#o0150` - `#o0152`: `PushAddress`, `SetSpToAddress`, `SetSpToAddressSaveTos`
  - `#o0175`: `LoopDecrementTos`
  - `#o0230` - `#o0231`: `PointerPlus`, `PointerDifference`
  - `#o0300`: `Add`, `Sub`, `Mul`
  - `#o0340`: `Pop`
  - `#o0341`: `Movem`

These opcodes directly form the foundation for our `ivory-core` instruction decoder and disassembler.
