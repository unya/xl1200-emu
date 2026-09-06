# Symbolics Ivory Hardware Revisions & Platform Architecture

This document specifies the silicon revisions of the Symbolics Ivory processor (I-Machine) and details the physical motherboard families (**Merlin**, **Domino**, **MacIvory**, and **Zora**) that integrate it.

All specifications are derived directly from canonical Genera 8.3 sources:
- [`genera-original/sys.sct/i-sys/configuration.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/configuration.lisp) (`si:machine-model`, `local-boards`, board flavors, ECO registers)
- [`genera-original/sys.sct/i-sys/io-register-definitions.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/io-register-definitions.lisp) (Merlin ECO & interrupt registers; Domino registers and DS1286 NVRAM)
- [`genera-original/sys.sct/i-sys/sysdef.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/sysdef.lisp) (`%REGISTER-CHIP-REVISION`, ALU Rev 3 bits, memory controls)
- [`genera-original/sys.sct/i-sys/sysdf1.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/sysdf1.lisp) (Rev 4 registers: address mask, microsecond clock)
- [`genera-original/sys.sct/i-sys/opdef.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/opdef.lisp) & [`i-compiler/i-instruction-set.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-compiler/i-instruction-set.lisp) (canonical opcode tables)

---

## 1. Ivory Processor Silicon Revisions

The hardware revision of the CPU is readable at runtime via `%REGISTER-CHIP-REVISION` (`0o0020`):

| Silicon Revision | Introduction | Architectural Enhancements & Differences |
|:---:|:---:|:---|
| **Ivory Rev 1** | 1987 | Initial VLSI implementation of the I-Machine architecture. 40-bit tagged word data paths, 18-bit packed instruction decoding, on-chip stack cache, 256-word PHT paging. |
| **Ivory Rev 2** | 1988 | Bug fixes for instruction prefetch timing and memory pipeline synchronization. |
| **Ivory Rev 3** | 1989 | Extended ALU and condition evaluation hardware in `%%ALU-*` (`sysdef.lisp`):<br>- `%%ALU-OUTPUT-CONDITION` (bit 22)<br>- `%%ALU-ENABLE-CONDITION-EXCEPTION` (bit 23)<br>- `%%ALU-ENABLE-LOAD-CIN` (bit 24) |
| **Ivory Rev 4** | 1990 | Added dedicated on-chip hardware registers (`sysdf1.lisp`):<br>- `%REGISTER-ADDRESS-MASK` (`0o0037`): Physical address masking.<br>- `%REGISTER-MICROSECOND-CLOCK` (`0o0047`): Free-running 1 MHz hardware real-time clock. |

---

## 2. Hardware Platform Architecture & Motherboard Families

Genera 8.3 categorizes machines into four primary physical hardware families via `local-boards` and `si:machine-model` in `configuration.lisp`:

```text
+---------------------------------------------------------------------------------------+
|                                 IVORY PROCESSOR BUS                                   |
+---------------------------+---------------------------+-------------------------------+
|       MERLIN FAMILY       |       DOMINO FAMILY       |       MACIVORY FAMILY         |
|  XL400, XL1200, XL1201,   |  NXP1000 Server           |  MacIvory Model 1, 2, 3       |
|  UX400S/G, UX1200S/G      |  (Minima Headless System) |  (NuBus Coprocessor Boards)   |
+---------------------------+---------------------------+-------------------------------+
```

### 2.1 The Merlin Family (XL400, XL1200, XL1201, UX400, UX1200)
The Merlin architecture was Symbolics' primary standalone workstation and VME coprocessor platform:
- **Board Flavors**: `merlin-main-board`, `merlin-io-board`, `merlin-memory-board`.
- **Motherboard Revisions**: Detected via `%%merlin-eco-register-main` (`<3:0>`). Bit 3 (`%%XL1201-eco-subfield-main`) identifies XL1201 motherboards.
- **XL400 Identification**: Entry-level Merlin configuration with fixed I/O slot 0 (`(find-merlin-boards :force-io-0 t)`).
- **Merlin Interrupt Register**: Mapped at `#x201` (Merlin-I coprocessor) and `#x0A00000C` (Merlin-II physical memory). Manages Timers 0/1/2, VMEbus interrupts, Western Digital WD33C93 SCSI, Merlin ESDI disk controller, Zilog serial DMA, and Intel 82586/82596 Ethernet.
- **Memory Subsystem**: Configured with up to 8 MegaWords (8MW) of physical RAM (`0x00000000` .. `0x007FFFFF`), preserving an unmapped 0.5 MW guard gap before the monochrome video framebuffer and motherboard registers at `0x00880000` (`0o0042000000`).

### 2.2 The Domino Family (NXP1000 & Minima)
Developed under the engineering project name **"Domino"** alongside **"Minima"** (Symbolics' unreleased headless real-time Lisp system), this architecture was commercialized as the **NXP1000** rackmount/embedded server:
- **Board Flavors**: `domino-main-board`, `domino-expansion-board`.
- **Integrated Peripherals**:
  - Dual Intel 82596 Ethernet CPU ports (`#x48000000`, `#x48800000`).
  - 8032 microcontroller communications mailbox (`#x41000000`).
  - Domino control, flags, reset, and interrupt registers (`#x41001000` .. `#x41006002`).
  - Dedicated 32 KW I/O buffer memory (`#x4A000000`).
  - Dallas DS1286 Real-Time Clock, Watchdog Timer & NVRAM (`#x09000000`).
  - Hardware BCD serial number register (`#x4100800C`).

### 2.3 The MacIvory Family (Model 1, Model 2, Model 3)
NuBus coprocessor cards designed for Apple Macintosh II and Quadra hosts:
- **Model 1 & 2**: Identified by `(emb-board-major-version)`.
- **Model 3**: Supports up to 8 MW onboard RAM (`MacIvoryModel3MaxMemory = 0x00800000L`).
- **Communication Substrate**: Uses big-endian to little-endian shared memory communication area (`EMB-COMMUNICATION-AREA`, magic identifier `'EMBD'`), message channels, and ring queues.

### 2.4 The Zora Family (MB400)
Multibus / OEM embedded Ivory board variant reporting machine model `:|MB400|`.

---

## 3. Instruction Set Architecture Summary

Ivory macroinstructions are decoded from 40-bit tagged words into 18-bit halfwords (Even `<17:0>`, Odd `<35:18>`) or fullword instructions (`0o50`..`0o57`), defined canonically in [`genera-original/sys.sct/i-sys/opdef.lisp`](file:///home/pl/projects/ivory/genera-original/sys.sct/i-sys/opdef.lisp):

- **Arithmetic & Logic**: `Add` (`0o300`), `Sub` (`0o301`), `Multiply` (`0o202`), `Quotient` (`0o203`), `UnaryMinus` (`0o114`), `Logand` (`0o302`), `Logior` (`0o304`), `Logxor` (`0o305`).
- **Predicates**: `Eq` (`0o270`), `Eql` (`0o263`), `EqualNumber` (`0o260`), `Greaterp` (`0o262`), `Lessp` (`0o261`), `Zerop` (`0o34`), `Plusp` (`0o36`), `Minusp` (`0o35`), `TypeMember` (`0o40`..`0o47`).
- **List Primitives**: `Car` (`0o0`), `Cdr` (`0o1`), `SetToCar` (`0o140`), `SetToCdr` (`0o141`), `Rplaca` (`0o200`), `Rplacd` (`0o201`), `Endp` (`0o2`).
- **Control & Function Calling**: `StartCall` (`0o10`), `FinishCall` (`0o134`..`0o136`), `CallCompiledEven/Odd` (`0o50`..`0o51`), `CallIndirect` (`0o52`), `CallGeneric` (`0o53`), `ReturnSingle` (`0o115`), `ReturnMultiple` (`0o104`).
- **Data Movement & Block I/O**: `Push` (`0o100`), `Pop` (`0o340`), `Movem` (`0o341`), `Block0Read`..`Block3Read` (`0o120`..`0o127`), `Block0Write`..`Block3Write` (`0o30`..`0o33`).
- **Logic & AI Instructions**: `Dereference` (`0o13`), `Unify` (`0o237`), `PushLocalLogicVariables` (`0o103`), `PushGlobalLogicVariable` (`0o55`), `LogicTailTest` (`0o14`).
