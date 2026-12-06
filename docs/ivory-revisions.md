# Symbolics Ivory Hardware Revisions & Platform Architecture

This document specifies the silicon revisions of the Symbolics Ivory processor (I-Machine) and summarizes the four physical motherboard families (**Merlin**, **Domino**, **MacIvory**, and **Zora**) that integrate it.

All specifications are derived directly from canonical Genera 8.3 sources (local developer assets, not committed to this repository) and cross-verified against [`emu/include/ivory_hw.h`](../emu/include/ivory_hw.h):
- `genera-original/sys.sct/i-sys/configuration.lisp` (`si:machine-model`, `local-boards`, board flavors, ECO registers)
- `genera-original/sys.sct/i-sys/io-register-definitions.lisp` (Merlin-II core, cache, ECO & interrupt registers; Domino registers and DS1286 NVRAM)
- `genera-original/sys.sct/i-sys/sysdef.lisp` (`%REGISTER-CHIP-REVISION`, ALU Rev 3 bits, memory controls)
- `genera-original/sys.sct/i-sys/sysdf1.lisp` (Rev 4 registers: address mask, microsecond clock)
- `genera-original/sys.sct/i-sys/opdef.lisp` & `genera-original/sys.sct/i-compiler/i-instruction-set.lisp` (canonical opcode tables)

For complete bit-level CPU, memory, and peripheral documentation, see the [Hardware Reference Manual](hardware-reference/README.md).

---

## 1. Ivory Processor Silicon Revisions

The hardware revision of the CPU is readable at runtime via `%REGISTER-CHIP-REVISION` (`#o0020`):

| Silicon Revision | Introduction | `%REGISTER-CHIP-REVISION` | Architectural Enhancements & Differences |
| :--- | :---: | :---: | :--- |
| **Ivory Rev 1** | 1987 | `1` | Initial VLSI implementation of the I-Machine architecture: 40-bit tagged word data paths, 18-bit packed instruction decoding, 128-word on-chip stack cache, 256-word PHT paging. |
| **Ivory Rev 2** | 1988 | `2` | Instruction prefetch timing and memory pipeline synchronization fixes. |
| **Ivory Rev 3** | 1989 | `3` | Extended ALU and condition evaluation hardware in `%%ALU-*` (`sysdef.lisp`):<br>- `%%ALU-OUTPUT-CONDITION` (bit 22)<br>- `%%ALU-ENABLE-CONDITION-EXCEPTION` (bit 23)<br>- `%%ALU-ENABLE-LOAD-CIN` (bit 24) |
| **Ivory Rev 4 / 4A** | 1990 | `4` | Production XL1200 / UX1200S / NXP1000 silicon (target of `emu/`):<br>- `%REGISTER-ADDRESS-MASK` (`#o0037`): Physical address masking.<br>- `%REGISTER-MICROSECOND-CLOCK` (`#o0047`): Free-running 1 MHz hardware real-time clock.<br>- Hardware trap vector dispatch (`*TRAP-DISPATCH-TABLE*` at `VMA 0xF8040000`, `PMA 0x00040000`) and refined Rev 4/4A microstate & trap-mode handling. |

*(Software VLM implementations return `5` for `%REGISTER-CHIP-REVISION` and do not include physical Boot PROMs, FEP firmware, or motherboard peripherals.)*

---

## 2. Hardware Platform Architecture & Motherboard Families

Genera 8.3 categorizes physical machines into four hardware families via `local-boards` and `si:machine-model` in `configuration.lisp`:

```text
+---------------------------------------------------------------------------------------+
|                                 IVORY PROCESSOR BUS                                   |
+---------------------------+---------------------------+-------------------------------+
|     MERLIN / MERLIN-II    |       DOMINO FAMILY       |       MACIVORY FAMILY         |
|  XL400, XL1200, XL1201,   |  NXP1000 Server           |  MacIvory Model 1, 2, 3       |
|  UX400S/G, UX1200S/G      |  (Minima Headless System) |  (NuBus Coprocessor Boards)   |
+---------------------------+---------------------------+-------------------------------+
```

### 2.1 The Merlin / Merlin-II Family (XL400, XL1200, XL1201, UX400, UX1200S)

The Merlin architecture was Symbolics' primary standalone 6U VMEbus workstation and Sun coprocessor platform (see [Volume 4](hardware-reference/04-merlin-ii-core-and-vmebus.md) and [Volume 5](hardware-reference/05-xl1200-workstation-peripherals.md) for full register maps):

- **Board Flavors**: `merlin-main-board`, `merlin-io-board`, `merlin-memory-board`.
- **Motherboard & Board Revision Detection**: Read from `MERLIN_VME_TIMEOUT_PMA` (`0x0A000008`, VME Timeout / Board ECO register, default `MERLIN_ECO_DEFAULT = 0xFFF5FFF1`: Main=`1`, Mem0/1/2=`0xF` absent by default and synthesized to `1` when expansion boards are attached, IO0=`5` upgraded XL1200, IO1/IO2=`0xF` absent). Bit `<3>` of the main nibble (`%%XL1201-eco-subfield-main`) distinguishes XL1201 from XL1200. Entry-level XL400 fixes I/O slot 0 via `(find-merlin-boards :force-io-0 t)`.
- **Main ECC DRAM**: Up to **8 MegaWords** contiguous main RAM (`0x00000000..0x007FFFFF`), plus wired Boot Comm / Boot PROM at `0x07FE0000..0x07FEFFFF` (`#o777400000..#o777577777`).
- **Merlin-II C-Bus Core**: Intel 82C54 3-channel PIT (`0x08000000`), Mostek MK48T02 2 KB NVRAM & BCD TOD clock (`0x09000000..0x090007FF`), On-Board Memory Cache Control (`0x0A000004`), and the 32-bit `%merlin-ii-interrupt` register (`0x0A00000C`) aggregating Timers 0/1/2, VMEbus/VIC068 interrupts, and I/O Board 0/1 peripherals.
- **Merlin I/O Board 0**:
  - 64-KWord (256 KiB) shared DMA SRAM (`0x40000000..0x4000FFFF`)
  - **Signetics SCN26562/68562 DUSCC** (`0x44017000/7100`) + **Intel 8237A 4-channel DMAC** (`0x44017200/7300`) for the SLB keyboard/mouse console and RS-232 serial port
  - **Western Digital WD33C93A SCSI** (`0x44015000`, `0x44017800/7900`, `0x4401A000..B800`, 32 KiB ring at `0x40005000`)
  - **National DP8466 ESDI** (`0x44020000`)
  - **Intel 82586 Ethernet** (`0x44016000 <7:5>` shared with the 32-byte I/O Board 0 ID ROM in `<15:8>`)
  - **Monochrome Console VRAM** (`0x48000000`, `64 KW` hardware / `1152×880` visible, 64-word stride, LSB-leftmost) with `VIDEO_VPOS` (`0x44024000`), `VIDEO_CTRL` (`0x4402C000`), and Signetics SCN2674 AVDC (`0x4402D000..1`)

### 2.2 The Domino Family (NXP1000 & Minima)

Developed under the engineering project name **"Domino"** alongside **"Minima"** (Symbolics' unreleased headless real-time Lisp system) and commercialized as the **NXP1000** rackmount/embedded server:
- **Board Flavors**: `domino-main-board`, `domino-expansion-board`.
- **Integrated Peripherals**:
  - Dual Intel 82596 Ethernet CPU ports (`0x48000000`, `0x48800000`).
  - Intel 8032 microcontroller communications mailbox (`0x41000000`).
  - Domino control, flags, reset, and interrupt registers (`0x41001000..0x41006002`).
  - Dedicated 32 KW I/O buffer memory (`0x4A000000`).
  - Dallas DS1286 Real-Time Clock, Watchdog Timer & NVRAM (`0x09000000`).
  - Hardware BCD serial number register (`0x4100800C`).

### 2.3 The MacIvory Family (Model 1, Model 2, Model 3)

NuBus coprocessor cards for Apple Macintosh II and Quadra hosts:
- **Model 1 & 2**: Identified by `(emb-board-major-version)`.
- **Model 3**: Supports up to 8 MW on-board RAM (`MacIvoryModel3MaxMemory = 0x00800000L`).
- **Communication Substrate**: Big-Endian-host / Little-Endian-Ivory shared memory communication area (`EMB-COMMUNICATION-AREA`, magic `'EMBD'`), message channels, and ring queues.

### 2.4 The Zora Family (MB400)

Multibus / OEM embedded Ivory board variant reporting machine model `:|MB400|`.

---

## 3. Instruction Set Architecture Summary

Ivory macroinstructions are decoded from 40-bit tagged words into 18-bit halfwords (Even `<17:0>`, Odd `<35:18>`) or fullword instructions (`#o50..#o57`), defined canonically in `genera-original/sys.sct/i-sys/opdef.lisp` and detailed in [Volume 2 — ISA & Execution Semantics](hardware-reference/02-isa-and-execution-semantics.md):

- **Arithmetic & Logic**: `Add` (`#o300`), `Sub` (`#o301`), `Multiply` (`#o202`), `Quotient` (`#o203`), `UnaryMinus` (`#o114`), `Logand` (`#o302`), `Logior` (`#o304`), `Logxor` (`#o305`).
- **Predicates**: `Eq` (`#o270`), `Eql` (`#o263`), `EqualNumber` (`#o260`), `Greaterp` (`#o262`), `Lessp` (`#o261`), `Zerop` (`#o34`), `Plusp` (`#o36`), `Minusp` (`#o35`), `TypeMember` (`#o40..#o47`).
- **List Primitives**: `Car` (`#o0`), `Cdr` (`#o1`), `SetToCar` (`#o140`), `SetToCdr` (`#o141`), `Rplaca` (`#o200`), `Rplacd` (`#o201`), `Endp` (`#o2`).
- **Control & Function Calling**: `StartCall` (`#o10`), `FinishCall` (`#o134..#o136`), `CallCompiledEven/Odd` (`#o50..#o51`), `CallIndirect` (`#o52`), `CallGeneric` (`#o53`), `ReturnSingle` (`#o115`), `ReturnMultiple` (`#o104`).
- **Data Movement & Block I/O**: `Push` (`#o100`), `Pop` (`#o340`), `Movem` (`#o341`), `Block0Read..Block3Read` (`#o120..#o127`), `Block0Write..Block3Write` (`#o30..#o33`).
- **Logic & AI Instructions**: `Dereference` (`#o13`), `Unify` (`#o237`), `PushLocalLogicVariables` (`#o103`), `PushGlobalLogicVariable` (`#o55`), `LogicTailTest` (`#o14`).

---

## 4. Related Documentation

- [Hardware Reference Manual Index](hardware-reference/README.md)
- [Memory Maps & I/O Information Spaces](memory-maps-and-io-spaces.md)
- [C11 Emulator Peripherals & Host Backends](emulator/peripherals-and-backends.md)
