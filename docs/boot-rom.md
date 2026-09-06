# Front End Processor (FEP) Boot ROM Specification

This document details the physical Front End Processor (FEP) Boot ROM architecture, memory mapping, 5-byte packing, reset vector dispatch, and boot handoff to the FEP kernel (`i328-kernel.fep` / `IFEP-Kernel`) and Genera 8.3 world images.

---

## 1. Recovered Physical ROM Images

The repository includes recovered physical EPROM dumps in `ivory-fep-roms/`:

- **FEP 3.20** (`ivory-fep-roms/fep320/`):
  - `115988-B.HEX` & `115988-b.bin` (64 KiB, low half)
  - `115989-B.HEX` & `115989-b.bin` (64 KiB, high half)
- **FEP 3.30** (`ivory-fep-roms/fep330/`):
  - `115988-E.HEX` & `115988-e.bin` (64 KiB, header string: `"IFEP prom"`)
  - `115989-E.HEX` & `115989-e.bin` (64 KiB)
  - `rom.dump` (128 KiB, concatenation of `115988-e.bin` and `115989-e.bin`, 26,214 words total)

---

## 2. Memory Mapping & Reset Vector

- **Address Range**: `0o777400000` to `0o777577777` (65,536 words / `0o200000` words in Zone 31).
- **CPU Reset Vector**: **`0o777400100`** (Even phase).
- **Physical Packing**: EPROMs pack 40-bit words in 5-byte sequences:
  `[Byte 0: Data<31:24>, Byte 1: Data<23:16>, Byte 2: Tag & CDR, Byte 3: Data<15:8>, Byte 4: Data<7:0>]`.
  Byte 2 contains CDR `<7:6>` and DTP tag `<5:0>`.
- **Reset Vector Endianness**: On physical EPROM dumps (`rom.dump`), the lower 16 bits of the reset vector at `0o777400100` are byte-swapped across the 16-bit hardware data bus (`0x622b` $\leftrightarrow$ `0x2b62`). Extracted coprocessor images (`Device-PROM`, `IFEP-Kernel`, and `genera-original/sys.sct/ifep/i328-kernel.fep`) are canonical and unswapped.

---

## 3. Boot Handoff to Genera 8.3 & FEP Kernel

1. **Hardware Self-Test & Diagnostic Loop**:
   The boot PROM executes hardware diagnostic routines mapped via dispatch prefixes `0x00f80000` (`0x00f80003`, `0x00f80300`, `0x00f80500`, `0x00f86003`, etc.).
2. **FEP Communication Area Initialization**:
   The PROM initializes the shared FEP communication area at physical memory `0o001011000`–`0o001011004` (`sysdf1.lisp`).
3. **FEP Kernel Loading**:
   The PROM loads and dispatches to the compiled FEP kernel (`i328-kernel.fep` / `IFEP-Kernel`). The kernel initializes physical device controllers (WD33C93 SCSI, Merlin ESDI, Intel 82596 Ethernet, Dallas DS1286 NVRAM).
4. **Lisp World Boot**:
   The FEP kernel mounts the boot partition from the disk (e.g. `macivory/MacIvory_Virginal_9GB.img` or Merlin SCSI/ESDI disks) or network, loads the Genera 8.3 world image (`genera_8_3.ilod`), initializes the Page Hash Table (PHT), sets `*SYSTEM-TYPE*`, and transfers execution to Lisp cold-boot at `0o001000000`.
