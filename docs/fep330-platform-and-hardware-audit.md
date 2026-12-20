# Symbolics FEP 3.30 Boot ROM Platform & Hardware Audit

## 1. Executive Summary & Provenance

This document records the reverse-engineering audit of the physical Symbolics Ivory FEP 3.30 Boot EPROM dump (user-supplied, git-ignored local-only file):
- **Source File**: `ivory-fep-roms/fep330/rom.dump` (concatenation of 64 KiB EPROMs `115988-e.bin` ‖ `115989-e.bin`)
- **Container Size**: 131,072 bytes (`"IFEP prom"` v330 sectioned container — LE `u32@9 = 330`, ASCII prefix `"IFEP promJ"`; **25,068** active 40-bit Ivory words across 2 checksummed sections, zero-padded to 128 KiB)
- **Zone 31 RAM Load Map**: Section 0 `0xF8001088..0xF80071F2` (24,938 words) + Section 1 `0xF8001000..0xF8001082` (130 words)
- **Cold-Boot Entry VMA**: **`0xF8007162`** (Even phase, unpacked by [`emu/src/shell/loader.c`](../emu/src/shell/loader.c); see [Boot PROM Specification](boot-rom.md))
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
- **Merlin Framebuffer**: Physical memory base `0x48000000` (512 KW via `DTP-PHYSICAL-ADDRESS`), 1152×896 1-bit monochrome console bitmap (64 words/row hardware stride).

---

## 4. Container Unpacking & Cold-Boot Sequence

### 4.1 Proven `"IFEP prom"` Container Format (Reconciling Earlier Notes)
Earlier raw-ROM notes interpreted the unparsed 128 KiB EPROM stream at offset `0o100` as a byte-swapped reset vector (`0x00f8622b` ↔ `0x2b62`) mapped flat at `0o0777400100`. Full decoding in [`emu/src/shell/loader.c`](../emu/src/shell/loader.c) (verified by booting FEP 3.30 and Genera 8.3) proved that the two 64 KiB chips (`115988` low ‖ `115989` high) instead store a checksummed **`"IFEP prom"`** (`v330`, `u32@9 = 0x0000014A` → LSB `'J'`) sectioned container with little-endian 5-byte words `[Data<7:0>, Data<15:8>, Data<23:16>, Data<31:24>, Tag&CDR]`, no hardware 16-bit bus byte-swapping, and cold-boot entry **`0xF8007162`**. See [Boot PROM Specification](boot-rom.md) and [FEP Boot ROM Structure](fep-rom-structure.md) for the exact binary layout.

### 4.2 Top-Level Cold-Boot Flow
1. **Stage-0 Initialization**: Populates the 64-word wired Boot Communication Area at `0xFFFE0000..0xFFFE003F` (PMA `0x07FE0000`, including `*BOOT-SPY-PC*` halt vector at `0xFFFE0010..0xFFFE0012` and Main Board ID ROM at `#o777400040` / `#o777400060`) and unpacks the two `"IFEP prom"` v330 sections into Zone 31 RAM (`0xF8001000..0xF80071F2`).
2. **Entry (`0xF8007162`, Even phase)**: Begins execution in `TRAP-MODE-FEP` (Mode 3), initializes stack cache bounds and control registers, reads the Main Board ID ROM and IO0 ID ROM (`0x44016000`), and probes Merlin-II peripherals (82C54 PIT, MK48T02 NVRAM, SCN68562 DUSCC + 8237A DMA, monochrome VRAM, ESDI, and WD33C93A SCSI).
3. **Device PROM & Kernel Handoff**: Displays the console boot banner, allows `Space` to enter the interactive Device PROM menu during the ~7-second countdown, and loads `kernel.fep` from SCSI disk (`FEP7:`) or ISO 9660 CD-ROM (`CART11:`).
