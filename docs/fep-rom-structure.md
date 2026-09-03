# Symbolics XL1200 / Ivory FEP Boot ROM Structure

## 1. Physical Architecture & Chip Configuration

The boot ROM subsystem on physical Symbolics Ivory hardware (such as the XL1200 / Merlin board) consists of two 64 KiB EPROMs:
- **Part 115988**: Lower 64 KiB address space (`0x00000`–`0x0FFFF`)
- **Part 115989**: Upper 64 KiB address space (`0x10000`–`0x1FFFF`)

Together, the two chips form a contiguous **128 KiB** (131,072 bytes) binary image (`rom.dump`), which the hardware maps directly into physical memory at octal:
**`0o777400000` to `0o777577777`**

In active ROM revisions:
- **FEP 3.30**: 125,401 active bytes (~25,080 words), with the remainder zero-padded up to 131,072.
- **FEP 3.20**: 124,151 active bytes (~24,830 words), with the remainder zero-padded up to 131,072.

---

## 2. 40-Bit Word Packing (5 Bytes per Word)

Ivory is a 40-bit tagged architecture. In the physical ROM storage, every 40-bit word is packed into **5 consecutive bytes** using the following layout:

```text
Byte Offset:   +0          +1          +2          +3          +4
Field:      [Data<31:24>] [Data<23:16>] [Tag & CDR] [Data<15:8>] [Data<7:0>]
```

### Tag & CDR Byte Format (Byte +2):
- **Bits <7:6> (2 bits)**: CDR Code:
  - `00_2` (0): `CDR-NEXT`
  - `01_2` (1): `CDR-ILLEGAL` (used for structured constants & array data)
  - `10_2` (2): `CDR-NORMAL`
  - `11_2` (3): `CDR-JUMP` / `CDR-NIL` (terminates list or branches)
- **Bits <5:0> (6 bits)**: Data Type (DTP) tag (in octal):
  - `0o00`: `Null`
  - `0o03`: `HeaderI` (Header immediate: compiled function & structure headers)
  - `0o10`: `Fixnum` (used for 32-bit immediate data & character streams)
  - `0o24`: `NIL`
  - `0o25`: `List`
  - `0o30`: `Symbol`
  - `0o34`: `CompiledFunction`
  - `0o50`..`0o57`: Full-word function calls (`CallCompiledEven`, `CallIndirect`, `IndirectPrefetch`, etc.)
  - `0o60`..`0o77`: Packed 18-bit halfword instructions (`PackedInstruction`)

### Data Payload (32 Bits):
- High 16 bits: `(Byte[0] << 8) | Byte[1]`
- Low 16 bits: `(Byte[3] << 8) | Byte[4]`
- 32-bit payload: `(Byte[0] << 24) | (Byte[1] << 16) | (Byte[3] << 8) | Byte[4]`

A total of `131,072 / 5 = 26,214` 40-bit Ivory words fit into the 128 KiB ROM image.

---

## 3. High-Level ROM Layout

```text
Address (Octal)     Word Index          Contents
---------------------------------------------------------------------------------
0o777400000..001    Word 0o000..001     ASCII Identification Header ("IFEP prom<Rev>")
0o777400002..007    Word 0o002..007     System initialization parameters & pointers
0o777400010..020    Word 0o010..020     Character lookup table & symbols
0o777400021..062    Word 0o021..062     Driver method dispatch table (CompiledFunction refs)
0o777400063..077    Word 0o063..077     Primary device definition (MERLIN-VIDEO-MEMORY)
0o777400100         Word 0o100          HARDWARE RESET VECTOR (0o777400100)
0o777400101..1000   Word 0o101..0o1000  Subsystem driver definitions (SCSI, ESDI, Tape)
0o777401125..end    Word 0o1125..end    Compiled Functions (Flavors classes & drivers)
```

---

## 4. Reset Sequence & Boot Vector (`0o777400100`)

Upon cold reset or power-on:
1. The Ivory CPU hardware resets internal registers and sets:
   - `PC = 0o777400100` (Even phase)
2. At word `0o100` (address `0o777400100`), the ROM contains a `DTP-COMPILED-FUNCTION` object reference pointing to the primary bootloader entry point:
   - **FEP 3.30**: Points to function entry point `0x2b62` (`0o025542`).
   - **FEP 3.20**: Points to primary reset function entry point.
3. The Ivory CPU executes the initialization routine, which verifies memory, initializes stack registers, sets up the Front End Processor communication area (`0o001011000`), and begins hardware probe of video, disk, and console devices.

---

## 5. Recovered Device Drivers & Subsystems

The boot ROM contains an entire object-oriented driver ecosystem using Symbolics **Flavors**:
- **Video Subsystems**:
  - `MERLIN-VIDEO-MEMORY`, `PHOTON-VIDEO-MEMORY`, `VME-VIDEO-MEMORY`, `SCREEN`, `WINDOW`, `SHEET`
- **Mass Storage & Controllers**:
  - `MERLIN-WD33C93-SCSI-CONTROLLER` (Western Digital 33C93 SCSI chip used on XL1200)
  - `WD33C93-SCSI-CONTROLLER`, `SCSI-CONTROLLER`, `DISK-CONTROLLER`
  - `SCSI-DISK`, `ESDI-DISK`, `SCSI-CDROM`, `SCSI-TAPE`, `BASIC-TAPE`
  - `CONSTANT-GEOMETRY-DISK`, `SIMPLE-DISK`, `BASIC-DISK`, `DISK-BUFFER`, `DISK-STREAM`
- **Console & Input**:
  - `MERLIN-HARDWARE-KEYBOARD`, `HARDWARE-KEYBOARD`, `SOFTWARE-KEYBOARD`, `KEYBOARD`
  - `CONSOLE-KEYBOARD`, `SERIAL-CONSOLE`, `EMBEDDED-CONSOLE`, `KEYBOARD-DEMULTIPLEXING-STREAM`
- **Core Flavors Architecture**:
  - `FLAVOR`, `VANILLA`, `CONDITION`, `REFERENCE-COUNTING-MIXIN`, `ENCAPSULATING-STREAM`
