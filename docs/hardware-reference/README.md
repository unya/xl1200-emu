# Symbolics Ivory & Merlin-II Hardware Reference Manual (`XL1200` & `UX1200S`)

This directory contains a standalone, clean-room, bit-exact architectural reference for the **Symbolics Ivory VLSI microprocessor (Revisions 1–4)** and its **Merlin-II VMEbus platform** in its two production configurations:
1. **Symbolics XL1200 / XL1201**: Standalone 6U VMEbus Lisp workstation with on-board monochrome framebuffer, keyboard/mouse/serial DMA, WD33C93A / AIC-6250 SCSI, Ciprico VME ESDI, Intel 82586 Ethernet, and Mostek MK48T02 NVRAM/TOD clock.
2. **Symbolics UX1200S**: Embedded 6U VMEbus coprocessor board for Sun-3 (`68020`/`68030`) and Sun-4 (`SPARC`) hosts, utilizing shared-memory **Embedded Life Support (`EMB`)** over the VMEbus dual Data/Tag slave windows.

> **Clean-Room Provenance ("System 0" Reference):**  
> Every constant, bitfield, opcode contract, hash equation, and register address in this manual and its companion C header (`ivory_hw.h`) is derived **exclusively** from the primary Symbolics hardware specifications and Genera 8.3 system sources:
> - `I_Machine/I-Machine_Architecture_Specification.pdf` & `I_Machine/Ivory_Processor_Technical_Summary.pdf`
> - `genera-original/sys.sct/i-sys/` (`sysdef.lisp`, `sysdf1.lisp`, `opdef.lisp`, `io-register-definitions.lisp`, `vme-defs.lisp`, `vme-bus.lisp`, `i-clocks.lisp`, `interrupts.lisp`, `wired-screen.lisp`, `merlin-scsi-hardware.lisp`, `configuration.lisp`)
> - `genera-original/sys.sct/i-compiler/` (`i-instruction-set.lisp`, `i-sysdef-support.lisp`, `disassemble.lisp`, `i-back-end.lisp`)
> - `genera-original/sys.sct/{storage,gc,network,serial,embedding,ifep}/`
> - `genera-original/sun/sun-ux-support/src/` (`life.h`, `embed.h`, `ivory.c`, `ivory_reset.c`, `cold.c`, `console.c`, `disk.c`, `network.c`, `signals.c`, `message.c`)
> - `docs/reference/extracted/xl_users_guide.txt`

---

## 1. Document & Header File Index

| File | Title & Contents |
| :--- | :--- |
| [**`ivory_hw.h`**](./ivory_hw.h) | **Compilable C99/C11 Hardware Header**: Defines `union IvoryWord` (`LispWord`) for any raw 40-bit Ivory word, `union IvoryHalfwordInstr`, all 64 `DTP` tags (`#o00..#o77`), CDR/header codes, all 256 opcodes (`#o000..#o377`), internal registers, `union IvoryControlRegister`, `struct IvoryPhtEntry`, `ivory_pht_hash()`, Merlin-II I-Bus/C-Bus registers, XL1200 peripheral ports, and LP64-safe (`int32_t`/`uint32_t`) UX1200S `EmbCommArea` & queue/channel definitions. |
| [**`01-cpu-data-types-and-registers.md`**](./01-cpu-data-types-and-registers.md) | **Volume 1 — CPU Architecture, Tagged Data Types & Internal Registers**: Ivory Revisions 1–4, 40-bit word layout, 5-byte PROM packing, VME Data/Tag split, all 64 `DTP` tags, structured object memory layouts (Symbol, Array/Leader, Bignum, Small Ratio, Character), all 12 hardware memory cycle types & tag action matrix, and all External Bus (`#o000..#o652`) & Scratchpad (`#o1000..#o1041`) internal registers. |
| [**`02-isa-and-execution-semantics.md`**](./02-isa-and-execution-semantics.md) | **Volume 2 — Instruction Set Architecture (ISA), Stack Frames & Execution Semantics**: `DTP-EVEN-PC` / `DTP-ODD-PC` sequencing, `CDR-JUMP` (`#o03`) single-instruction words, fullword constants & call starters (`#o50..#o57`), the 4 packed 18-bit instruction formats, stack addressing modes (`FP`, `LP`, `SP`, `SP-pop`, `Immediate`), complete 256-opcode reference table, two-phase calling (`StartCall` + `FinishCall`), lexical closures, and the hardware trap vector (`#o37001000000`). |
| [**`03-virtual-memory-paging-and-gc.md`**](./03-virtual-memory-paging-and-gc.md) | **Volume 3 — Virtual Memory, Page Hash Table (PHT), Map Cache & Garbage Collection**: 32-bit VMA hierarchy (256-word page, 64KW quantum, 2MW ephemeral half-level, 128MW zone), Zone 0 (Ephemeral) vs. Zone 31 (`VMA=PMA`), two-word PHT entry bitfields (`PHT0`, `PHT1`), exact 23-bit XOR equations for `%REGISTER-PHT-HASH-0..3`, `17x+1` rehash generator, 1,024-entry Map Cache read/write state machines, 128-word Stack Cache, and hardware GC transport/write barriers. |
| [**`04-merlin-ii-core-and-vmebus.md`**](./04-merlin-ii-core-and-vmebus.md) | **Volume 4 — Merlin-II Motherboard Core, Timers, Interrupts & VMEbus Architecture**: Internal I-Bus, B-Bus, and C-Bus architecture, complete physical memory map (`0x00000000`–`0x3FFFFFFF`), I-Bus Processor Config/Control/Memory Control registers (`#xFFFE0000..2`), C-Bus Interval Timer, Audio, 4-word B/C transceivers, Interrupt Control & Status register (`#x0A00000C`), and VMEbus master/slave bridges. |
| [**`05-xl1200-workstation-peripherals.md`**](./05-xl1200-workstation-peripherals.md) | **Volume 5 — Symbolics XL1200 / XL1201 Workstation Peripherals & Native I/O**: Monochrome console VRAM (`#x00880000`, `1152x896` & `800x1120`), `%CONSOLE-SHAPE-REGISTER` (`#xFFFF0120`), Z8530 serial/keyboard/mouse DMA, WD33C93A (`#x0B000000`) & AIC-6250 (`#x09000000`) SCSI, Ciprico Rimfire 3220 VME ESDI, Intel 82586 Ethernet (`#x0F000000`), MK48T02 NVRAM/TOD clock (`#x0E000000`), and physical FEP cold boot. |
| [**`06-ux1200s-embedded-life-support.md`**](./06-ux1200s-embedded-life-support.md) | **Volume 6 — Symbolics UX1200S Embedded Architecture & SunOS Life-Support Protocol**: Dual 64 MB VME Data/Tag slave mapping (`+0x00000000` / `+0x04000000`) and VME Control window (`+0x05000000`), complete 51-word `EmbCommArea` table at `PMA 0x00000100` (`'EMBD'`), bidirectional `host_to_guest_signals` / `guest_to_host_signals` & doorbell interrupts (`#x0A00000F`), `EmbQueue` lockless ring buffers, and Cold Load, Disk, Network, Console, and Message channels. |

---

## 2. Master Architectural Constants Cheat-Sheet

| Parameter | Value (Hex / Octal / Decimal) | Source Reference |
| :--- | :--- | :--- |
| **Word Width** | **40 bits** (`<39:38>` CDR, `<37:32>` DTP, `<31:0>` Pointer/Data) | `sysdef.lisp:120-137` |
| **Packed Instruction Width** | **18 bits** (`<17:10>` 8-bit opcode, `<9:0>` 10-bit specifier; Even `<17:0>`, Odd `<35:18>`) | `sysdef.lisp:747-760` |
| **Virtual Page Size** | **256 words** ($2^8$ words = 1,280 bytes at 5 bytes/word) | `sysdef.lisp:1630` |
| **Quantum Size** | **65,536 words** ($2^{16}$ words = 256 pages) | `sysdef.lisp:1636` |
| **Ephemeral Half-Level Size** | **2,097,152 words** ($2^{21}$ words = 32 quanta in Zone 0) | `sysdef.lisp:1642` |
| **Virtual Zone Size** | **134,217,728 words** ($2^{27}$ words = 128 MegaWords; 32 Zones total) | `sysdef.lisp:1648` |
| **Unmapped `VMA=PMA` Window** | **Zone 31** (`VMA 0xF8000000`–`0xFFFFFFFF`, `PMA = VMA & 0x07FFFFFF`) | `sysdef.lisp:1654` |
| **Contiguous Main DRAM Limit** | **8 MegaWords** (`PMA 0x00000000`–`0x007FFFFF`; guard gap at `0x00800000`–`0x0087FFFF`) | `wired-screen.lisp` |
| **XL1200 Monochrome VRAM Base** | **`PMA 0x00880000`** (`#o0042000000`, Zone 31 `VMA 0xF8880000`) | `wired-screen.lisp:20` |
| **UX1200S `EmbCommArea` Base** | **`PMA 0x00000100`** (Zone 31 `VMA 0xF8000100`, VME Data byte offset `0x00000400`) | `embed.h:84`, `life.h:61` |
| **Hardware Trap Vector Base** | **`VMA 0xF8040000`** (`#o37001000000`, `PMA 0x00040000`) | `sysdef.lisp:1704` |
| **FEP Communication Area** | **`PMA 0x00041200`** (`#o001011000`–`#o001011004`, Zone 31 `VMA 0xF8041200`) | `sysdef.lisp:1710` |
| **FEP Boot PROM Range** | **`PMA 0x07F80000`–`0x07F9FFFF`** (`#o777400000`–`#o777577777`, 64 KWords) | `sysdef.lisp:1720` |
| **CPU Hardware Reset Vector** | **`PMA 0x07F80040`** (`#o777400100`, `DTP-EVEN-PC`, `CR.TRAP-MODE = 3`) | `sysdef.lisp:1725` |

---

## 3. Critical Hardware Invariants for Clean-Room Implementation

1. **Packed Instruction Tag Overlap (`#o60..#o77`)**: When `word.q.data_type` is in `#o60..#o77` (`<37:36> == 11_2`), bits `<35:32>` are the top 4 bits of the **Odd** instruction's opcode (`<35:18>`), not a separate data type.
2. **`CDR-JUMP` (`#o03`) Single-Instruction Words**: When an instruction word has `cdr_code == 3`, executing its Even halfword (`<17:0>`) or fullword instruction advances `PC` directly to `(PC.vma + 1, DTP-EVEN-PC)`, skipping the Odd halfword.
3. **Fullword Call Starters (`#o50..#o57`) Do Not Branch Immediately**: `DTP-CALL-COMPILED-EVEN/ODD`, `DTP-CALL-INDIRECT`, and `DTP-CALL-GENERIC` push the 2-word frame header (`continuation`, `control`), load `%REGISTER-CONTINUATION`, set `CR.CALL-STARTED = 1`, and advance **sequentially** to `(PC.vma + 1, DTP-EVEN-PC)`. The actual control transfer happens at `FinishCall` (`#o134..#o137`).
4. **`finish-call-n` (`#o134`, `#o135`) Encodes `1 + nargs`**: The low 8 bits of the 10-bit immediate operand equal `N + 1` (e.g., `1` for 0 arguments, `3` for 2 arguments).
5. **Lexical Closure Extra Argument**: Calling a `DTP-LEXICAL-CLOSURE` (`#o32`) unpacks `[environment, function]`, pushes `environment` onto the stack immediately after the 2-word frame header, sets `CR.EXTRA-ARGUMENT = 1`, and sets `new_FP = SP - N - CR.EXTRA-ARGUMENT - 1`.
6. **Stack Addressing Mode `10_2` (`SP-pop` vs. `SP-relative`)**: In Format 1 (`operand-from-stack`), the 10-bit specifier always designates the **last** argument of a multi-operand instruction, but if `mode == 2` and `offset == 0` (`SP-pop`), that operand is popped from `SP` **before** any implicit stack arguments are popped.
7. **CDR Code Preservation on `data-write` and `bind-write`**: Memory cycle types `data-write` (`1`, used by `rplaca`, `rplacd`, `%p-store-contents`, `aset-1`) and `bind-write` (`5` / `3`) overwrite only bits `<37:0>` (`DTP` + `POINTER`), preserving the target memory word's existing 2-bit `CDR` code (`<39:38>`). Raw writes (`%memory-write` `#o234`, `%block-k-write` `#o030..#o033`) overwrite all 40 bits.
8. **Fake Access Bits in `VMA=PMA` (Zone 31) and `DTP-PHYSICAL-ADDRESS`**: Unmapped accesses synthesize `write_protect = 0`, `transport_trap = 0`, `modified = 1`, and `ephemeral_reference = 0x1F` so they never trigger PHT-update traps or GC transport traps.
9. **64-Bit Host (`LP64`) Struct Alignment for `EmbCommArea`**: Always use `int32_t` / `uint32_t` (never 64-bit `long`) for `EmbWord`, `EmbPtr`, and `EmbSignalMask` so every field in `EmbCommArea` and `EmbChannel` matches the 1-word (4-byte VME Data) hardware stride.
