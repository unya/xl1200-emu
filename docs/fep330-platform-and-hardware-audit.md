# Symbolics FEP 3.30 Boot ROM Platform & Hardware Audit

## 1. Executive Summary & Provenance

This document records the automated and manual reverse-engineering audit of the physical Symbolics Ivory Boot EPROM dump:
- **Source File**: [`ivory-fep-roms/fep330/rom.dump`](file:///home/pl/projects/ivory/ivory-fep-roms/fep330/rom.dump)
- **Total Size**: 131,072 bytes (26,214 40-bit Ivory words)
- **EPROM Mapping**: Formed by concatenating lower 64 KiB PROM (`115988`) and upper 64 KiB PROM (`115989`)
- **Memory Window**: Zone 31 VMA=PMA space: `0o0777400000`–`0o0777463225` (`0xF800_0000`..`0xF800_D139`)
- **CPU Reset Vector**: `0o0777400100` (`0x00f8622b`), jumping to unswapped address `0o0777425542` (`0x2b62`)
- **FEP Version Signatures**: `339.0`, `329.22`, `IFEP 3.30`

The audit definitively proves that `fep330/rom.dump` is **not** a single-model firmware image, but rather a **universal Symbolics multi-platform Boot ROM** supporting both standalone motherboards (Merlin family), coprocessor configurations (MacIvory family), modular industrial bus form factors (Zora MB400), rackmount realtime servers (Domino NXP1000), and software-assisted emulation targets.

---

## 2. Hardware Platform Support Matrix

The ROM contains dedicated platform configuration drivers, memory sizing routines, and diagnostic loops for the following 10 distinct platform targets:

| Platform Identifier | Internal Code / Architecture | Form Factor & Description | Word Index in ROM | Octal Address |
|---|---|---|---|---|
| **XL400** | Merlin Family | Standalone desktop workstation (single 82586 Ethernet, ESDI/SCSI) | 19845 | `0o0777446605` |
| **XL1200** | Merlin Family | High-performance workstation (dual SCSI, serial DMA, up to 8 MW RAM) | 19705 | `0o0777446371` |
| **UX400** | Merlin Coprocessor / Sun Host | SBus/VME coprocessor card hosted inside Sun-4 workstations | 19793 | `0o0777446521` |
| **UX1200** | Merlin Coprocessor / Sun Host | High-performance coprocessor card hosted inside Sun workstations | 19678 | `0o0777446336` |
| **MACIVORY-1&2** | MacIvory Family | NuBus coprocessor boards (Rev 1 and Rev 2 silicon, NuBus shared memory) | 19681 | `0o0777446341` |
| **MACIVORY-3** | MacIvory Family | NuBus coprocessor board (Rev 3/4 silicon, 8 MW onboard RAM) | 19724 | `0o0777446414` |
| **MacIvory** | MacIvory Family | Generic MacIvory life-support interface (`EMB-COMMUNICATION-AREA`) | 19778 | `0o0777446502` |
| **MB400** | Zora Family | Eurocard 4-board Multibus II (IEEE 1296) workstation/server set | 19850 | `0o0777446612` |
| **NXP1000** | Domino Family | 19" rackmount/embedded server (headless, 8032 microcontroller, dual 82596) | 19756 | `0o0777446454` |
| **ALPHA-VLM** | Alpha Virtual Lisp Machine | DEC Alpha OSF/1 64-bit emulation substrate compatibility | 19888 | `0o0777446660` |

---

## 3. Peripheral Controllers & Clock Frequency Profiles

### 3.1 Clock Frequencies
The ROM includes clock configuration tables and timing calibration delay loops for two primary hardware clocking generations:
- **80 MHz** (Found at word index 19701 `0o0777446365` and 19879 `0o0777446647`): Standard clock frequency for Ivory Rev 1/2 systems (XL400, UX400, MacIvory-1&2).
- **100 MHz** (Found at word index 19957 `0o0777446765`): High-frequency clock profile for Ivory Rev 3/4 systems (XL1200, UX1200, MacIvory-3, NXP1000).

### 3.2 Peripheral Chips & Controller Subsystems
- **WD33C93 SCSI Bus Controller**: Found at word index 356 (`0o0777400544`). Handles SCSI bus arbitration, target selection, SASR register access, and 1,280-byte sector DMA transfers.
- **DISK-CONTROLLER**: Found at word index 444 (`0o0777400674`). High-level disk interface dispatching between SCSI (`WD33C93`) and Merlin ESDI disks.
- **ISO9660 & CD-ROM**: Found at word index 19839 (`0o0777446577`) and 19796 (`0o0777446524`). Authentic CD-ROM boot support for Genera installation media.
- **Merlin Framebuffer**: Physical memory base `0x0088_0000` (`0o0042000000`), 1280x1024 1-bit monochrome video bitmap.

---

## 4. Reset Sequence & Diagnostic Calling Convention

### 4.1 Bus Byte-Swapping on Physical EPROMs
On the physical motherboard 16-bit hardware data bus, the lower 16 bits of each 32-bit payload in EPROM are byte-swapped:
- Raw EPROM data at `0o0777400100`: `0x00f8622b`
- Low 16 bits: `0x622b` <-> `0x2b62`
- Effective word target: `0x2b62` (Word 11,106 = `0o0777425542`)

### 4.2 Top-Level Reset Execution Flow
1. **Cycle 1**: CPU resets to `0o0777400100` (Even phase).
2. **Cycle 2**: Immediate branch to `0o0777425542`.
3. **Cycles 2..150**: Diagnostic self-tests:
   - Sets stack cache bounds: `%REGISTER-STACK-CACHE-LOWER-BOUND` = `0o20000`.
   - Initializes SP = `0o20240`, FP = `0o20240`, LP = `0o20240`.
   - Tests memory control registers and cache controls (`%REGISTER-ICACHE-CONTROL`, `%REGISTER-MAP-CACHE-CONTROL`).
   - Senses hardware platform ID from ROM location `0o0777400040` / `0o0777400060`.
   - Probes WD33C93 SCSI SASR and Merlin ESDI status registers.
4. **Cycle 151**: Completes diagnostic verification and executes `ReturnMultiple` to enter the primary FEP command monitor loop or bootloader.
