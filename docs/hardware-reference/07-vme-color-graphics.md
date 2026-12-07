# Volume 7 — VMEbus Color Graphics: Univision UDC-3400 & Symbolics FrameThrower (Photon + AVP)

This volume documents the VMEbus color graphics subsystems supported by the **Symbolics XL1200 / XL1201** (Merlin-II) under Genera 8.3 and IFEP:

1. A concise summary of the **Merlin-II VMEbus / VIC068** host bridge and the **Univision UDC-3400 (Intel 82786)** 8-bit color display controller (cross-referencing [Volume 4](./04-merlin-ii-core-and-vmebus.md) and [`docs/color-graphics-plan.md`](../color-graphics-plan.md)).
2. A register-level hardware and protocol specification for the **Symbolics FrameThrower (Photon + AVP)** high-resolution 8-bit / 24-bit / 32-bit color graphics and video subsystem, derived directly from Genera 8.3 primary sources:
   - Compiled Genera 8.3 FrameThrower drivers (`genera-original/sys.sct/color/framethrower/*.ibin*`), disassembled and verified via [`tools/ivasm/`](../../tools/ivasm/) (`17/17` lossless round-trip disassembly verification including `ifep/i328-framethrower.sync.~1~`).
   - High-level Genera color screen driver (`genera-original/sys.sct/color/photon.lisp.~119~`).
   - Cold-boot / console FrameThrower driver (`genera-original/sys.sct/i-sys/console.lisp`, `framethrower-ccu-console`).
   - Sync timing sources (`genera-original/sys.sct/color/framethrower/sync/{cadbuffer,ntsc,pal,hdtv,misc}.lisp*`) and IFEP binary sync profile (`genera-original/sys.sct/ifep/i328-framethrower.sync.~1~`).
   - Board-level silicon photography of a Symbolics Photon card (`PCBA 170857`, `S/N 388`, 1990) archived from Peter Paine's Symbolics hardware gallery (`asl.dsl.pipex.com/symbolics/photos/xl/DSC_7954-photon.jpg`), paired with Weitek XL-Series documentation (`XL-Series Overview`, `XL-8236`, `XL-8237`), which enabled **100% (`153,198 / 153,198` words, `0` unknown)** disassembly of `microload-74.ibin` and `i328-framethrower.sync.~1~` via `tools/ivasm/bin/ivasm disasm-asq`.

Any remaining unexercised diagnostic bitfields not directly observed in these primary sources are explicitly marked **`TBD`**.

---

## 1. Merlin-II VMEbus Bridge & Univision UDC-3400 Overview

### 1.1 Merlin-II VMEbus / VIC068 Access Model

On Merlin-II (XL1200/XL1201), VMEbus graphics boards live in the A32/A24 VMEbus address space bridged by the **Cypress VIC068** VMEbus Interface Controller (see [Volume 4 §6](./04-merlin-ii-core-and-vmebus.md#6-vmebus-master-vic068--ux1200s-slave-windows) for complete VIC068 and polled/direct register definitions):

- **Direct VMEbus Master Window**: Ivory PMA `0xC0000000..0xFFFFFFFF` (1 GiB aperture). Bits `<29:28>` select the Merlin-II hardware data shuffle (`0` = none, `1` = byte, `2` = nibble, `3` = bit); bits `<27:0>` drive VME word address `A29:2`; VME `A31:30` are supplied by `merlin-ii-vme-direct-am-register` (`0x88000040<1:0>`).
- **Polled VMEbus Window**: `0x88000080` (data + `<29:28>` shuffle), `0x880000C0` (polled write), `0x88000100` (polled read / IACK), `0x88000140` (`SIZ`/`IA`/`MWB`).
- **Word vs. Byte Addressing in Genera Drivers**: All FrameThrower `FT:` address constants are **32-bit VME word addresses** (`A31:2`). Low-level helpers `FT:READ-VME` and `FT:WRITE-VME` (`xl-io.ibin`) shift the word address left by 2 (`lsh 2`) before calling `CLI::BUS-READ-INTERNAL` / `CLI::BUS-WRITE-INTERNAL` with `:byte-size 4`, `:shuffle :none` (0), and A32 non-privileged data access (`AM = 0x09`, confirmed in `console.lisp`).

### 1.2 Univision UDC-3400 (Intel 82786 GP) Summary

The **Univision UDC-3400** is a third-party single-slot VMEbus 8-bit/24-bit/32-bit color display board supported by Genera 8.3 (`genera-original/sys.sct/color/univision.lisp`, `univision-82786.lisp`, `i-sys/console.lisp`). It pairs an **Intel 82786 Graphics Coprocessor** with three **Brooktree Bt458** 256×24-bit RAMDACs, two 1-bit overlay planes, 512 KiB Display List SRAM, and an 8 MiB dual-ported VRAM framebuffer (`2048×1024×32` backing, `1280×1024` active visible area).

| VME Offset (relative to `0x90000000`) | Resource | Summary |
| :--- | :--- | :--- |
| `+0x000000..+0x00000F` | Board Control / Status / Vector / Plane Mask | Board ID `0xC000`, `VBLANK`/`INT`, VME IRQ vector, 32-bit plane mask. |
| `+0x000100..+0x00012F` | 3× Brooktree Bt458 RAMDACs | Red (`+0x100`), Green (`+0x110`), Blue (`+0x120`); floating-high upper lanes (`0xF01` probe). |
| `+0x000200..+0x00027F` | Intel 82786 Internal Registers | BIU (`+0x200..+0x21F`), GP (`+0x220..+0x23F`), and DP (`+0x240..+0x27F`) 16-bit BE registers. |
| `+0x100000..+0x17FFFF` | Overlay 0 & Overlay 1 | Two 256 KiB 1-bpp overlay planes (`:bit` shuffle). |
| `+0x180000..+0x1FFFFF` | 82786 Display List SRAM | 512 KiB GP command-list SRAM (`logxor index 1` halfword permutation). |
| `+0x800000..+0xFFFFFF` | 8 MiB Main Framebuffer | `2048×1024` pixels (`:byte` 8 bpp or `:none` 24/32 bpp). |

> **Cross-Reference**: See [`docs/color-graphics-plan.md`](../color-graphics-plan.md) (§3–§5) for the complete Univision UDC-3400 register map and C11 emulator implementation (`emu/src/vme_univision.c`), and [`docs/framethrower-architecture-and-pipelines.md`](../framethrower-architecture-and-pipelines.md) for a concise architectural overview of FrameThrower's three execution pipelines, lock-free command queues, and HLE emulation strategy. The remainder of this volume provides the complete register-level specification for the native **Symbolics FrameThrower (Photon + AVP)** hardware.

---

## 2. Symbolics FrameThrower System Architecture

**FrameThrower** is Symbolics' native 6U/9U VMEbus color graphics and broadcast video platform (part of the XL1200/MacIvory product family; Lisp package `FT:` in `genera-original/sys.sct/color/framethrower/defsystem.lisp.~23~`).

```text
+-----------------------------------------------------------------------------+
|                    Merlin-II VMEbus (A32D32, AM=0x09)                       |
+-----+-------------------------+-------------------------+-------------------+
      |                         |                         |
      | Slot 0..7               | Slot 0..7               | Slot 0..7
+-----v-----------------+ +-----v-----------------+ +-----v-------------------+
|  Photon Board 0 (Red) | | Photon Boards 1..3    | | Optional AVP Board(s)   |
|  PN 0x00029B69        | | (Green, Blue, Alpha)  | | - NTSC/PAL-AVP 0x29B83  |
|  - 8 MB VRAM (2 MW)   | | - 8 MB VRAM each      | | - 601-AVP      0x29B9F  |
|  - 8x Drawing Proc.   | | - Synchronized via    | | - Universal-AVP 0x29BA5 |
|  - ASQ (56-bit ucode) | |   Frontplane / Baby   | |   Video sync & digitizer|
|  - 16 KW Scratchpad   | |   Backplane Interboard| |   (DVC bus -> Photon)   |
|  - 4x 8-bit RAMDACs   | |   Data Bus            | +-------------------------+
|  - Optional FPU       | +-----------------------+
+-----------------------+
```

### 2.1 Board Topologies & VRAM Capacity

Confirmed from `(FLAVOR:METHOD FRAMEBUFFER-WORD-LENGTH FRAMEBUFFER)` and `FRAMEBUFFER-BYTE-LENGTH` (`basic.ibin`) and `INITIALIZE-FRAMEBUFFER` (`initialization.ibin`):

| Configuration | Photon Boards | VRAM Address Window | Physical VRAM | Typical Pixel Modes |
| :--- | :---: | :---: | :---: | :--- |
| `:SINGLE-BOARD` | 1 | `0x00200000` words (2 MW) | **8 MB** (`0x00800000` B) | 8-bit pseudo-color (unfolded) or 32-bit RGBA (`:FOLDED` on 1 board) |
| `:TWO-BOARD` | 2 | `0x00400000` words (4 MW) | **16 MB** (`0x01000000` B) | 16-bit / dual-component |
| `:THREE-BOARD` | 3 | `0x00800000` words (8 MW) | **24 MB** (`0x01800000` B) | 24-bit RGB |
| `:FOUR-BOARD` | 4 | `0x00800000` words (8 MW) | **32 MB** (`0x02000000` B) | 32-bit RGBA (Red, Green, Blue, Alpha boards) |

**Key architectural concepts**:
- **Folded vs. Unfolded**: A single Photon board holds 8 MB of VRAM (`2 MW`). In **unfolded 8-bit mode**, each board supplies one 8-bit component (R, G, B, or A) across a 4-board set, or a single 8-bit indexed screen on a 1-board system. In **folded 32-bit mode** (`VDP-CONTROL-2.FOLDED-MODE = 1`, `DP-ALU-n.FOLDED = 1`), a single Photon board packs all four 8-bit RGBA components (`32 bpp`) into its 8 MB VRAM at 1/4 the pixel count (2M pixels total).
- **8 Drawing Processors (DPs) per Photon**: Each Photon board carries **8× `L1A3686 PHOTON DP`** ASICs (`DP-CONFIGURATION.DPS-PER-BOARD = 8-DPS`), assigned to 8 bitplanes (`BITPLANE = component * 8 + i` for `i = 0..7` in `SETUP-DPS`, `photon-operations.ibin`), paired with **2× `L1A3707` (`P/N 116220`) `PHOTON VDP`** Video Display Processors, **4× Brooktree `Bt462KG135`** 135 MHz 8-bit RAMDACs, and a **`Bt438KC`** clock generator.
- **Address Sequencer (ASQ)**: Combines a **Weitek `XL-8136` Program Sequencing Unit (PSU)**, a **Weitek `XL-8137` 32-bit Integer Processing Unit (IPU)**, Symbolics' custom **`PHOTON ASQ`** companion ASIC, and an optional **Weitek `XL-3132` (`WTL 3132`)** FPU socket. It executes **56-bit horizontal microinstructions** stored across `MICROCODE-BANK-0` (`<31:0>`, native `XL-8136`/`XL-8137` word) and `MICROCODE-BANK-1` (`<55:32>`, 24-bit Photon horizontal control word), driving video scanout via the **Block Index Table (BIT)** and processing asynchronous 2D/3D/compositing commands from the **Scratchpad Memory** ring buffer (`*MAIN-QUEUE*`).
- **Hardware Revisions**: `(FLAVOR:METHOD HARDWARE-VERSION PHOTON)` (`basic.ibin`) returns **`1`** if any Photon board in the framebuffer has `SERIAL-NUMBER < 400` (`0x190`), and **`2`** otherwise. `microload-74.ibin` ships separate `rev-1` and `rev-2` builds of `Photon-Main-Microcode` (version 85).

---

## 3. VMEbus Address Space, Slot Probing & ID PROM Layout

### 3.1 Address Formation (`hardware-definitions.ibin`)

A FrameThrower system occupies a configurable VMEbus aperture of **16 MW (64 MB)**, **32 MW (128 MB)**, **64 MW (256 MB)**, or **128 MW (512 MB)** (`MAIN-CONTROL.SYSTEM-SIZE`), aligned on a **16 MW (`0x01000000` word / `0x04000000` byte)** boundary (`system-number` ∈ `0..63`, occupying VME word bits `<29:24>` = VME byte bits `<31:26>`).

Three address-constructor functions in `hardware-definitions.ibin` define the exact VME **32-bit word address** layout:

| Function | Bit Formula (32-bit VME Word Address) | Effective Word Bits |
| :--- | :--- | :--- |
| `MAKE-LOCAL-DEVICE-ADDRESS (base slot offset)` | `(dpb base (byte 6 24) (dpb slot (byte 3 20) offset))` | `<29:24>` = system base (`0..63`), `<23>` = `1` (from `offset`), `<22:20>` = slot (`0..7`), `<19:0>` = local register/RAM offset |
| `MAKE-GLOBAL-DEVICE-ADDRESS (base offset)` | `(dpb base (byte 6 24) (dpb 7 (byte 4 20) offset))` | `<29:24>` = system base (`0..63`), `<23:20>` = `#x7` (`0111₂`), `<19:0>` = broadcast register/RAM offset |
| `MAKE-MODE-ADDRESS (base mode-number offset)` | `(dpb mode-number (byte 3 24) (dpb base (byte 6 24) offset))` | `<29:27>` = system base high bits (in 128 MW systems), `<26:24>` = mode segment (`0..7`), `<23:0>` = display-memory / DP offset |

**VMEbus Base Addressing & Board Count (CCU Primary vs. Dual-Head Color System)**:
- **Primary CCU Console (`--color-primary`, Milestone 4a)**: System `0` at VME A32 byte base **`0x00000000`** (`0x00000000..0x1FFFFFFF`, `512 MiB`, `VME_FRAMETHROWER_CCU_BASE`), required by stock `i-sys/console.lisp:586–620` hardcoded octal VME word offsets:
  - `#o41001000` = `0x00840200` → **`DISPLAY-MEMORY-MODE-0`** (`slot 0`, offset `0x00840200`)
  - `#o41001540..#o41001543` = `0x00840360..0x00840363` → **`RAMDAC-CONTROL-0..3`** (`slot 0`)
  - **Auto board count**: Defaults to **1-board (`:SINGLE-BOARD`)** (`slot 0`, 8 MiB VRAM, `MAIN-CONTROL.BABY-BACKPLANE = 0`) because Genera 8.3's `framethrower-ccu-console` (`i-sys/console.lisp`) hardcodes `:bits-per-pixel 8` when Color/S-Graphics is loaded, while Genera 8.3's FrameThrower driver (`FT:SPAN-FOR-WIDTH` / `FT:INITIALIZE-FRAMEBUFFER`) explicitly rejects 8bpp on multi-board systems (`Error: Specifying 8 bits per pixel for a multi board system not allowed yet`).
- **Dual-Head Color System Default (Milestones 4b–4c)**: System `8` at VME A32 byte base **`0x20000000`** (`0x20000000..0x3FFFFFFF`, `512 MiB`, `VME_FRAMETHROWER_DEFAULT_BASE`), keeping the 512 MiB FrameThrower aperture disjoint from `IVPV` (`0xFE000000`), `IVFB` (`0xF8000000`), and Univision (`0x90000000`). `PROBE-FOR-PHOTON-SYSTEM` discovers it automatically while scanning `system-number` `0..63`.
  - **Auto board count**: Defaults to **4-board (`:FOUR-BOARD`)** (4 Photon Rev 2 boards in slots `0..3` = Red/Green/Blue/Alpha, `MAIN-CONTROL.BABY-BACKPLANE = 1`, `4 × 8 MiB = 32 MiB` unified RGBA VRAM). Overridable via `--color framethrower[:<base>][:1b|:4b]`, `--framethrower-boards <auto|1|4>`, `.scm` `:framethrower-boards`, or the Machine Setup UI toggle.
- Notice that octal `#o40000000` = hex `0x00800000` (bit 23 = local device space). Thus `slot 0` local devices start at `+0x00800000` words (`+0x02000000` bytes from system VME byte base), `slot 1` at `+0x00900000` words, ..., `slot 7` at `+0x00F00000` words, and **global broadcast** devices (`MAIN-CONTROL.GLOBAL-ACCESS-ENA = 1`) sit at `+0x00700000` words (`+0x01C00000` bytes).

> **Note on `MAKE-MODE-ADDRESS` overlap**: In a 128 MW (`512 MB`) system, segments `0..7` span 8 × 16 MW = 128 MW (`word bits <26:24>` = `0..7`). Within segment `0` (`DISPLAY-MEMORY-MODE-0`), the upper half of the 16 MW block (`0x00700000..0x00FFFFFF` words) decodes Global (`0x007xxxxx`) and Local (`0x008xxxxx..0x00Fxxxxx`) device spaces, while the lower half (`0x00000000..0x006FFFFF`) decodes `MODE-0` DP registers (`0x00000000..0x0000001F`) and Fill-mode VRAM windows (`0x00080000`, `0x00100000`, `0x00180000`).

### 3.2 Slot Probing (`probe.ibin`)

Genera discovers FrameThrower boards dynamically via `PROBE-FOR-PHOTON-SYSTEM` and `PROBE-SYSTEM-SLOTS` (`genera-original/sys.sct/color/framethrower/probe.ibin`):

1. `PROBE-FOR-PHOTON-SYSTEM` iterates `system-number` from **`0` to `63`** (`0x00000000` to `0xFC000000` VME byte addresses in 64 MB steps).
2. For each `system-number`, `PROBE-SYSTEM-SLOTS` computes:
   ```lisp
   system-id-prom-base = (dpb system-number (byte 6 24) #x00840000)
   ```
   and iterates `slot` from **`0` to `7`**:
   ```lisp
   id-prom-base = (dpb slot (byte 3 20) system-id-prom-base)
   ```
3. For each `(system-number, slot)`:
   - Calls `PROBE-VME` on word `id-prom-base + 0` (catching `SYS:BUS-ERROR`). If a bus error occurs, the slot is empty.
   - Reads the 32-bit **Part Number** (`READ-PART-NUMBER` at `+3..+6`).
   - Calls `PROBE-VME` on word `id-prom-base + 7` (catching `SYS:BUS-ERROR`).
   - Reads the 32-bit **Serial Number** (`READ-SERIAL-NUMBER` at `+7..+10`) and deduplicates against previously seen serial numbers (preventing double-detection when a board aliases across multiple base addresses).
   - Maps Part Number to board flavor via `BOARD-TYPE-FROM-PART-NUMBER`.

### 3.3 ID PROM Layout & Board Signatures (`probe.ibin`, `basic.ibin`)

Each Photon and AVP board maps a 32-entry **ID PROM** at local word offset **`+0x00840000`** (`#o41000000`, byte offset `+0x02100000` from slot base). Every 32-bit VME word carries **one 8-bit byte in bits `<7:0>`** (`(ldb (byte 8 0) word)` in `READ-ID-PROM`, `basic.ibin`):

| Word Offset | Field | Width / Encoding | Verified Value / Meaning |
| :---: | :--- | :--- | :--- |
| `+0` | Checkword 0 | 8-bit (`<7:0>`) | **`0xAA`** (checked as signed `-86` in `IDENTIFY-BOARD`) |
| `+1` | Checkword 1 | 8-bit (`<7:0>`) | **`0x55`** (`85`) |
| `+2` | Board Type / Subtype | `<7:4>` Type, `<3:0>` Subtype | Encoded board family/subtype nibble pair |
| `+3..+6` | **Part Number** | 32-bit little-endian (`+3` = `<7:0>` .. `+6` = `<31:24>`) | Board type selector (see table below) |
| `+7..+10` | **Serial Number** | 32-bit little-endian (`+7` = `<7:0>` .. `+10` = `<31:24>`) | Unique board SN; **`SN < 400` (`0x190`) ⇒ Photon Hardware Rev 1**, **`SN ≥ 400` ⇒ Rev 2** |
| `+11` | Manufactured Rev | 8-bit (`<7:0>`) | `:MANUFACTURED` hardware revision integer |
| `+12` | Major Rev | 8-bit (`<7:0>`) | `:MAJOR` ("functions as rev ~d") |
| `+13` | Minor Rev / ECO | 8-bit (`<7:0>`) | `:MINOR` letter: `(code-char (+ byte 65))` (`0` = `'A'`, `1` = `'B'`, ...) |
| `+14..+15` | Date Manufactured | 16-bit LE (`+14` = `<7:0>`, `+15` = `<15:8>`) | Days since Universal Time `2587698000` (`1982-01-01 05:00:00 UTC` / EST midnight; `× 86400`) |
| `+26`, `+27` | Extra Revision Info | 8-bit (`<7:0>`) each | Additional revision / ECO fields read by `IDENTIFY-BOARD` |
| `+30` | Checkword 2 | 8-bit (`<7:0>`) | **`0x00`** |
| `+31` | Checkword 3 | 8-bit (`<7:0>`) | **`0xFF`** |

**Verified Board Part Numbers** (`BOARD-TYPE-FROM-PART-NUMBER` in `probe.ibin`):

| Part Number (Hex) | Part Number (Dec) | Genera Flavor / Board Type | Notes |
| :---: | :---: | :--- | :--- |
| `0x00029B69` | `170857` | **`PHOTON`** | Standard Symbolics Photon framebuffer board |
| `0x00000000` | `0` | **`PHOTON`** | Accepted as fallback alias for `PHOTON` in `BOARD-TYPE-FROM-PART-NUMBER` |
| `0x00029B83` | `170883` | **`NTSC/PAL-AVP`** | Broadcast composite/component NTSC/PAL Analog Video Processor |
| `0x00029B9F` | `170911` | **`601-AVP`** | CCIR-601 digital video interface / framegrabber |
| `0x00029BA5` | `170917` | **`UNIVERSAL-AVP`** | High-resolution / HDTV Universal Analog Video Processor |

---

## 4. Photon Hardware Register & Memory Map

All offsets in this section are extracted verbatim from `DEFINE-ADDRESS-MAP PHOTON` and `DEFINE-REGISTER` forms in `genera-original/sys.sct/color/framethrower/photon-hardware.ibin.~15~`, cross-checked with `photon-operations.ibin.~17~` and `i-sys/console.lisp`.

### 4.1 Photon Local Device Address Map (`PHOTON`)

Word offsets are relative to the Photon's local base `(dpb system (byte 6 24) (dpb slot (byte 3 20) 0))`. Multiply word offset by `4` for VME byte offset; octal equivalents match `console.lisp`.

| Word Offset (Hex) | Word Offset (Octal) | Byte Offset (Hex) | Register / Region Name | Access | Summary |
| :---: | :---: | :---: | :--- | :---: | :--- |
| `0x00800000` | `#o40000000` | `0x02000000` | **`SCRATCHPAD-MEMORY`** | R/W | 16+ KW (32-bit) shared SRAM: FPU scratch, BIT/Vertical/Main ASQ queues, consumer pointers (§4.9) |
| `0x00840000` | `#o41000000` | `0x02100000` | **`ID-PROM`** | RO | 32-word board identification PROM (§3.3) |
| `0x00840100` | `#o41000400` | `0x02100400` | **`VMEBUS-INTERRUPT`** | R/W | VMEbus interrupt vector ID (`<4:0>`) & IRQ level (`<7:5>`) |
| `0x00840200..207` | `#o41001000..1007` | `0x02100800..81C` | **`DISPLAY-MEMORY-MODE-0..7`** | R/W | Address-translation mode registers for the 8 VRAM segments (`0..7`) |
| `0x00840208` | `#o41001010` | `0x02100820` | **`DISPLAY-MEMORY-CONFIGURATION`** | R/W | VRAM column size, bus address size, arbiter priority & test |
| `0x0084020A` | `#o41001012` | `0x02100828` | **`REFRESH-PERIOD`** | R/W | DRAM refresh clock divider (`<8:0>`, default `371` = `0x173`) |
| `0x0084020B` | `#o41001013` | `0x0210082C` | **`REFRESH-COUNT`** | RO | Current refresh counter (`<8:0>`) |
| `0x0084020C` | `#o41001014` | `0x02100830` | **`ASQ-COMMUNICATION`** | RO | ASQ/Bus status handshake nibbles (`<3:0>` ASQ, `<7:4>` Bus) |
| `0x0084020F` | `#o41001017` | `0x0210083C` | **`ASQ-REVISION`** | RO | ASQ ASIC revision byte (`<7:0>`) |
| `0x00840300` | `#o41001400` | `0x02100C00` | **`MAIN-CONTROL`** | R/W | Master control: DP enable, resets, component ID, system size, ASQ run/step, global access |
| `0x00840320` | `#o41001440` | `0x02100C80` | **`FRAMEGRABBER-CONTROL`** | R/W | Framegrabber trigger/SOF status & grab enable |
| `0x00840340` | `#o41001500` | `0x02100D00` | **`INTERBOARD-CONTROL`** | R/W | Multi-board frontplane/baby-backplane bus routing & handshake |
| `0x00840360..363` | `#o41001540..1543` | `0x02100D80..D8C` | **`RAMDAC-CONTROL-0..3`** | R/W | Indirect 4×8-bit RGBA RAMDAC address, control, alternate & primary palette ports (§4.5) |
| `0x00840368` | `#o41001550` | `0x02100DA0` | **`PAN`** | R/W | VDP horizontal fine pan (`<4:0>`) |
| `0x00840369` | `#o41001551` | `0x02100DA4` | **`ZOOM`** | R/W | VDP horizontal zoom factor − 1 (`<7:0>`) |
| `0x0084036A` | `#o41001552` | `0x02100DA8` | **`VDP-CONTROL-2`** | R/W | Color map segment, overlay mode, alternate map, stencil & folded-mode control |
| `0x0084036B` | `#o41001553` | `0x02100DAC` | **`VDP-CONTROL-3`** | R/W | Overlay RGB replacement enables, zero-count status, update timing |
| `0x0084036C..36D` | `#o41001554..1555` | `0x02100DB0..DB4` | **`LINE-START-0` / `LINE-START-1`** | R/W | VDP active line start (`<7:0>` low / `<7:0>` high) |
| `0x0084036E..36F` | `#o41001556..1557` | `0x02100DB8..DBC` | **`LINE-LENGTH-0` / `LINE-LENGTH-1`** | R/W | VDP active line length (`<7:0>` low / `<7:0>` high) |
| `0x00840370` | `#o41001560` | `0x02100DC0` | **`VIDEO-BACKTIMING`** | R/W | Fine (`<7:0>`) and coarse (`<18:9>`) video backtiming delay |
| `0x00840380` | `#o41001600` | `0x02100E00` | **`VIDEO-CONFIGURATION`** | R/W | Genlock, pixel clock divisor, HSYNC PLL, EEPOT bit-bang, sync/field/vertical/clock-error status |
| `0x008403A0` | `#o41001640` | `0x02100E80` | **`DEBUG-MEMORY`** | R/W | Hardware debug register/RAM (`TBD` internal layout) |
| `0x008403C0` | `#o41001700` | `0x02100F00` | **`FPU-CONTROL`** | R/W | Optional FPU daughterboard control (`<20>` `FPU-RESET`; tested by `CHECK-FOR-FPU`) |
| `0x00880000` | `#o42000000` | `0x02200000` | **`MICROCODE-BANK-0`** | R/W | ASQ microcode store low 32 bits (`<31:0>` of 56-bit microinstruction) |
| `0x008C0000` | `#o43000000` | `0x02300000` | **`MICROCODE-BANK-1`** | R/W | ASQ microcode store high 24 bits (`<23:0>` = `<55:32>` of 56-bit microinstruction) |

> **Global Broadcast Space**: When `MAIN-CONTROL.GLOBAL-ACCESS-ENA` (`bit 12`) is set on a Photon board, writes to the Global device address (`bits<23:20> = 0x7`, i.e., `0x00700000` for Scratchpad, `0x00740300` for `MAIN-CONTROL`, etc.) broadcast simultaneously to all enabled Photon boards in the framebuffer. `ENABLE-GLOBAL-ACCESS` (`initialization.ibin`) enables `GLOBAL-ACCESS-ENA` on all Photons during `INITIALIZE-COMMAND-QUEUE` so command-queue writes to `GLOBAL-SCRATCHPAD-POINTER` (`+0x00700000`) feed all 1–4 boards in parallel.

### 4.2 Display Memory Mode & Configuration Registers

#### `DISPLAY-MEMORY-MODE-0..7` (`+0x00840200..0x00840207`, `#o41001000..#o41001007`)

Each of the 8 registers controls how VMEbus accesses to mode segment `0..7` (`MAKE-MODE-ADDRESS` bits `<26:24>`) are translated into VRAM or DP register accesses:

| Bits | Field Name | Access | Values / Meaning |
| :---: | :--- | :---: | :--- |
| `<3:0>` | `ADDRESS-MODE` | R/W | `0` = `16-BIT`, `1` = `8-BIT`, `2` = `4-BIT`, `3` = `2-BIT`, `4` = `PIXEL` (32-bit RGBA), `6` = `8-BIT-COMPONENT`, `7` = `16-BIT-COMPONENT`, `11` (`#o13`) = `PLANE` (1-bit per pixel), `13` (`0xD`) = `FILL-EXPAND`, `14` (`0xE`) = `FILL-MASK`, `15` (`0xF`) = `FILL-INVERSE` |
| `<4>` | `PROCESS` | R/W | Drawing Processor process context selector (`0` or `1`) |
| `<5>` | `FILL/DP-ACCESS` | R/W | `1` = map DP registers (`+0..31`) & Fill-mode apertures (`+0x80000`, `+0x100000`, `+0x180000`) into this segment (used on segment `0`) |
| `<7:6>` | `COMPONENT-ADDRESS` | R/W | Component index (`0` = R, `1` = G, `2` = B, `3` = A) for component modes |
| `<8>` | `MODE-ENABLE` | R/W | `1` = enable VME decoding for this segment; `0` = disabled |

**Default Segment Assignment** (confirmed in `photon.lisp.~119~:777–778` and `SETUP-ASQ-FOR-DP-ACCESS` in `photon-operations.ibin`):
- **Segment 0**: `FILL/DP-ACCESS = 1` (DP registers + `FILL-EXPAND`/`FILL-MASK`/`FILL-INVERSE`)
- **Segment 1**: `PLANE` (`ADDRESS-MODE = 11`, `MODE-ENABLE = 1`)
- **Segment 2**: `2-BIT` (`ADDRESS-MODE = 3`)
- **Segment 3**: `4-BIT` (`ADDRESS-MODE = 2`)
- **Segment 4**: `8-BIT` (`ADDRESS-MODE = 1`)
- **Segment 5**: `16-BIT` (`ADDRESS-MODE = 0`)
- **Segment 6**: `PIXEL` (`ADDRESS-MODE = 4`)
- **Segment 7**: Disabled (`MODE-ENABLE = 0`)
- **CCU Console Override** (`i-sys/console.lisp:586–592`): Writes `0x10B` (`(dpb 1 (byte 1 8) #o13)` = `MODE-ENABLE=1`, `ADDRESS-MODE=PLANE`, `FILL/DP-ACCESS=0`) directly to `DISPLAY-MEMORY-MODE-0` (`#o41001000`) so the cold console accesses bitplane 0 directly at VME segment 0 (`+0x00000000`).

#### `DISPLAY-MEMORY-CONFIGURATION` (`+0x00840208`)

| Bits | Field Name | Access | Values / Meaning |
| :---: | :--- | :---: | :--- |
| `<1:0>` | `COLUMN-ADDRESS-SIZE` | R/W | `0` = `8-BITS`, `1` = `9-BITS` (default), `2` = `10-BITS`, `3` = `11-BITS` |
| `<2>` | `ARBITER-TEST-ENA` | R/W | Memory arbiter test mode enable |
| `<3>` | `BUS-CYCLE-INTERRUPTIBLE` | R/W | Active-low (`0` = interruptible) |
| `<4>` | `BUS-ASQ-PRIORITY` / `BUS-RAS-PRIORITY` | R/W | Active-low arbiter priority select |
| `<6:5>` | `BUS-ADDRESS-SIZE` | R/W | `0` = `24-BITS`, `1` = `25-BITS`, `2` = `26-BITS`, `3` = `27-BITS` |

#### `REFRESH-PERIOD` (`+0x0084020A`), `REFRESH-COUNT` (`+0x0084020B`), `ASQ-COMMUNICATION` (`+0x0084020C`), `ASQ-REVISION` (`+0x0084020F`), `VMEBUS-INTERRUPT` (`+0x00840100`)

- `REFRESH-PERIOD<8:0>` (R/W): DRAM refresh period in clocks (initialized to **`371`** = `0x173` by `INITIALIZE-BOARD`).
- `REFRESH-COUNT<8:0>` (RO): Current refresh counter.
- `ASQ-COMMUNICATION`: `<3:0>` = `ASQ-STATUS` (RO), `<7:4>` = `BUS-STATUS` (RO).
- `ASQ-REVISION<7:0>` (RO): Hardware revision of ASQ silicon.
- `VMEBUS-INTERRUPT`: `<4:0>` = `ID` (5-bit VME interrupt vector ID), `<7:5>` = `LEVEL` (3-bit VMEbus IRQ level `1..7`).

### 4.3 `MAIN-CONTROL`, `FRAMEGRABBER-CONTROL`, `INTERBOARD-CONTROL`

#### `MAIN-CONTROL` (`+0x00840300`)

| Bits | Field Name | Access | Polarity / Values |
| :---: | :--- | :---: | :--- |
| `<0>` | `DP-ENABLE` | R/W | `1` = enable Drawing Processors (must be `0` while programming `DP-CONFIGURATION` in `SETUP-DPS`) |
| `<1>` | `MEM-RESET` | R/W | **Active-low** (`0` = hold display memory in reset, `1` = normal operation) |
| `<4:3>` | `COMPONENT` | R/W | Color component assigned to this Photon: `0` = `RED`, `1` = `GREEN`, `2` = `BLUE`, `3` = `ALPHA` |
| `<7:5>` | `SYSTEM-SIZE` | R/W | VME address decode window size: `0` = `16MW`, `1` = `32MW`, `3` = `64MW`, `7` = `128MW` |
| `<8>` | `ASQ-RESET` | R/W | **Active-low** (`0` = reset ASQ PC to `0`, `1` = release reset) |
| `<9>` | `SINGLE-STEP` | R/W | `1` = single-step ASQ execution |
| `<11>` | `RAMDAC-READ-ENA` | R/W | `1` = enable reading back from `RAMDAC-CONTROL-2/3` |
| `<12>` | `GLOBAL-ACCESS-ENA` | R/W | `1` = accept writes to Global broadcast space (`0x007xxxxx`) |
| `<13>` | `GLOBAL-READ-ENA` | R/W | `1` = respond to reads from Global space |
| `<14>` | `DVC-OUT` | R/W | Enable Digital Video Channel output |
| `<15>` | `LOCAL-SYNC-FROM-FRONTPLANE` | R/W | **Active-low** (`0` = accept local sync from frontplane) |
| `<16>` | `DVC-IN` | RO | Digital Video Channel input status |
| `<17>` | `BABY-BACKPLANE-PRESENT` | RO | `1` = multi-board baby backplane detected |
| `<18>` | `RUN` | R/W | `1` = run ASQ microcode, `0` = halt ASQ |
| `<19>` | `INTERRUPT` | R/W | Software/host interrupt assertion (`TBD` exact edge semantics) |
| `<20>` | `INTERBOARD-FIFO-FULL` | RO | **Active-low** (`0` = interboard data FIFO full) |

> **ASQ Start/Stop Sequence (`STOP` / `START` / `STOP-AND-START` = `START-UCODE-FROM-0`, `photon-operations.ibin`)**:
> - `STOP`: clears `MAIN-CONTROL.RUN = 0`.
> - `START`: sets `MAIN-CONTROL.RUN = 1`.
> - `STOP-AND-START` (`START-UCODE-FROM-0`): clears `RUN = 0`, pulses `ASQ-RESET = 0` (asserted), then releases `ASQ-RESET = 1` and sets `RUN = 1` so the ASQ starts fetching microcode from PC `0` (`*RESET`).

#### `FRAMEGRABBER-CONTROL` (`+0x00840320`) & `INTERBOARD-CONTROL` (`+0x00840340`)

- **`FRAMEGRABBER-CONTROL`**: `<18>` = `TRIGGER` (RO), `<19>` = `START-OF-FRAME` (RO), `<20>` = `FRAMEGRAB` (R/W).
- **`INTERBOARD-CONTROL`**: `<18:16>` = `WRITE-ADDRESS` (3-bit destination slot), `<19>` = `BROADCAST`, `<20>` = `ASQ-INTERBOARD-ENABLE`, `<21..24>` = `HANDSHAKE-0..3-OUT`, `<25..28>` = `HANDSHAKE-0..3-IN` (RO).

### 4.4 Video Display Processor (VDP) & `VIDEO-CONFIGURATION` Registers

#### VDP Timing & Overlay Registers (`+0x00840368..0x00840370`)

| Word Offset | Register | Bitfields |
| :---: | :--- | :--- |
| `+0x00840368` | **`PAN`** | `<4:0>` `X` (5-bit horizontal fine pixel pan) |
| `+0x00840369` | **`ZOOM`** | `<7:0>` `X` (8-bit horizontal zoom − 1; `0` = 1×) |
| `+0x0084036A` | **`VDP-CONTROL-2`** | `<1:0>` `COLOR-MAP` (`0..3` segment of 1024-entry palette), `<3:2>` `OVERLAY` (`0` = `NIL`, `1` = `ALPHA-7-6`, `2` = `ALPHA-5-4`, `3` = `COMPARE`), `<4>` `ALTERNATE-REPLACEMENT`, `<5>` `ALTERNATE-MAP`, `<6>` `STENCIL-VISIBILITY-MODE`, `<7>` `FOLDED-MODE` (`1` = 32-bit folded on 1 board, `0` = unfolded 8-bit/component) |
| `+0x0084036B` | **`VDP-CONTROL-3`** | `<0>` `OVERLAY-RED`, `<1>` `OVERLAY-GREEN`, `<2>` `OVERLAY-BLUE`, `<3>` `REPLACE-WHEN` (`0` = `ZERO`, `1` = `NONZERO`), `<4>` `ZERO-COUNT` (RO), `<5>` `UPDATE-ON-BLANK`, `<6>` `UPDATE-ON-VSYNC`, `<7>` `UPDATE-NOW` |
| `+0x0084036C..36D` | **`LINE-START-0` / `LINE-START-1`** | `<7:0>` each (16-bit active video start offset) |
| `+0x0084036E..36F` | **`LINE-LENGTH-0` / `LINE-LENGTH-1`** | `<7:0>` each (16-bit active video length = `(width >> 2) - 2` folded / `(width >> 4) - 2` unfolded) |
| `+0x00840370` | **`VIDEO-BACKTIMING`** | `<7:0>` `FINE`, `<18:9>` `COARSE` |

#### `VIDEO-CONFIGURATION` (`+0x00840380`)

| Bits | Field Name | Access | Values / Behavior |
| :---: | :--- | :---: | :--- |
| `<0>` | `GENLOCK` | R/W | `1` = genlock to external sync |
| `<1>` | `SYNC-SOURCE` | R/W | `0` = internal, `1` = external / backplane |
| `<2>` | `BACKPLANE-SYNC-OUTPUT-ENABLE` | R/W | `1` = drive sync onto baby backplane (set only on `*SYNC-MASTER-BOARD*`, default `:RED`) |
| `<5:3>` | `FREE-RUN-HSYNC-CLOCK` (`<3>`), `-LATCH` (`<4>`), `-DATA` (`<5>`) | R/W | Serial bit-bang interface to free-running HSYNC synthesizer (`SET-FREE-RUN-HSYNC`) |
| `<6>` | `XSYNC` | R/W | External sync select |
| `<7>` | `RESET-VIDEO` | R/W | **Active-low** (`0` = reset video clocks/PLL, `1` = run) |
| `<9:8>` | `PIXEL-CLOCK-DIVISOR` | R/W | `0` = `/8`, `1` = `/4`, `2` = `/2`, `3` = `/1` |
| `<10>` | `FOLDED-DVC` | R/W | **Active-low** (`0` = folded DVC bus) |
| `<11>` | `VDP-TEST` | R/W | VDP test mode |
| `<13:12>` | `DVC-OUT-CONTROL` | R/W | DVC output source select |
| `<14>` | **`SOFT-SPARE`** | R/W | **Critical clock-sync handshake flag!** `ENABLE-FRAME-RESET-OUTPUT` sets bit `14` = `1`; `ENSURE-SYNC-VIDEO-CLOCKS` (`photon-operations.ibin:155–169`) spins polling `VIDEO-CONFIGURATION & 0x4000` until the sync microcode clears bit `14` back to **`0`**! |
| `<15>` | `CLEAR-CLOCK-ERROR` | R/W | Write `1` then `0` to clear latched `CLOCK-ERROR` (`CLEAR-VIDEO-CLOCK-ERROR`) |
| `<23:16>` | `EEPOT` controls | R/W | Serial/step controls for `2H-ELIM` and `HPULSE` digital potentiometers (`STEP-EEPOT`) |
| `<24>` | `EVEN-FIELD` / `ODD-FIELD` | RO | Interlaced field indicator |
| `<25>` | **`VERTICAL`** | RO | Vertical blanking / retrace active status |
| `<26>` | `FRAME-RESET` | RO | Frame reset pulse status |
| `<27>` | `SYNC-PRESENT` | RO | External sync signal detected |
| `<28>` | `BACKPLANE-XSYNC` | RO | Backplane external sync status |
| `<29>` | **`CLOCK-ERROR`** | RO | Video PLL clock error flag (`SYNC-VIDEO-CLOCKS` loops resetting video until `CLOCK-ERROR == 0`) |

### 4.5 Indirect RAMDAC Protocol (`RAMDAC-CONTROL-0..3` at `+0x00840360..0x00840363`)

Each Photon board houses **4 parallel 8-bit RAMDACs** — confirmed on Photon `PCBA 170857` silicon as **4× Brooktree `Bt462KG135`** 135 MHz 10-bit-indexed RAMDACs packed in a single 32-bit VME word (**bits `<7:0>` = Red, `<15:8>` = Green, `<23:16>` = Blue, `<31:24>` = Alpha/Stencil**). Confirmed verbatim from `photon-operations.ibin`, `screen.ibin` (`WRITE-COLOR-MAP`, `WRITE-COLOR-STENCIL`, `WRITE-ALTERNATE-MAP`), and `i-sys/console.lisp:593–625`:

| Word Offset | Octal Alias | Name | Function |
| :---: | :---: | :--- | :--- |
| `+0x00840360` | `#o41001540` | **`RAMDAC-CONTROL-0`** | Indirect **Address Low `<7:0>`** (replicated across all 4 byte lanes on write, or `<7:0>` in CCU single-channel writes) |
| `+0x00840361` | `#o41001541` | **`RAMDAC-CONTROL-1`** | Indirect **Address High `<9:8>`** (bits `<1:0>` of each byte lane) |
| `+0x00840362` | `#o41001542` | **`RAMDAC-CONTROL-2`** | Data port for **Alternate Color Palette** (`0x000..0x0FF`), **Overlay Palette** (`0x100..0x11F`), and **RAMDAC Control Registers** (`0x200..0x20C`) |
| `+0x00840363` | `#o41001543` | **`RAMDAC-CONTROL-3`** | Data port for **Primary Color Palette** (`0x000..0x3FF`, 1024 entries = four 256-entry segments selected by `VDP-CONTROL-2.COLOR-MAP<1:0>`) |

> **Auto-Increment & Readback**: Writing or reading `RAMDAC-CONTROL-2` or `RAMDAC-CONTROL-3` accesses the 10-bit internal RAMDAC address `(CONTROL-1<1:0> << 8) | CONTROL-0<7:0>` and **auto-increments** the 10-bit address counter after each access. Reading back requires `MAIN-CONTROL.RAMDAC-READ-ENA = 1`.
>
> **Multi-Board vs. Single-Board Packing**:
> - On a **single-board** system (`:SINGLE-BOARD`), all 4 byte lanes of the single Photon carry `{A, B, G, R}` (`R` in `<7:0>`, `G` in `<15:8>`, `B` in `<23:16>`, `A` in `<31:24>`).
> - On a **4-board** system (`:FOUR-BOARD`), each of the R/G/B boards uses its corresponding component byte lane for the main color map, while the **Alpha board** (`:ALPHA`) serves as the hardware **Color Stencil** palette (`WRITE-COLOR-STENCIL`, `screen.ibin:3148`).

**RAMDAC Indirect Control Registers** (`RAMDAC-CONTROL` map in `photon-hardware.ibin`, accessed via `RAMDAC-CONTROL-2` with indirect address `0x200 + offset`):

| Indirect Addr | Offset | Register Name | Standard Init (`INITIALIZE-RAMDAC`) | CCU Console Init (`console.lisp`) |
| :---: | :---: | :--- | :---: | :---: |
| `0x200` | `0` | `ID-REG` | RO (`Bt462KG135` ID register; `TBD` exact readback byte, unused during normal init) | — |
| `0x201` | `1` | `CR0` (Command Reg 0) | **`0x50`** | — |
| `0x202` | `2` | `CR1` (Command Reg 1) | **`0x00`** | — |
| `0x203` | `3` | `CR2` (Command Reg 2) | **`0xC8`** | — |
| `0x204` | `4` | `PIXEL-READ-MASK-LOW` | **`0xFF`** | **`0x01`** (1-bit plane 0 only!) |
| `0x205` | `5` | `PIXEL-READ-MASK-HIGH` | **`0x03`** (10-bit mask `0x3FF`) | **`0x00`** |
| `0x206` | `6` | `PIXEL-BLINK-MASK-LOW` | `0x00` | — |
| `0x207` | `7` | `PIXEL-BLINK-MASK-HIGH` | `0x00` | — |
| `0x208` | `8` | `OVERLAY-READ-MASK` | `0x00` / `0x1F` | — |
| `0x209` | `9` | `OVERLAY-BLINK-MASK` | `0x00` | — |
| `0x20C` | `12` | `TEST-REG` | Diagnostic | — |

### 4.6 Drawing Processor (DP) Registers & Fill Modes (`MODE-0` Address Map)

When `DISPLAY-MEMORY-MODE-0.FILL/DP-ACCESS = 1` (`bit 5`), segment 0 (`MAKE-MODE-ADDRESS base 0 offset`) exposes the 4-process DP control registers and three hardware Fill-Mode VRAM write windows (`photon-hardware.ibin`, `photon.lisp:587–601`):

| Segment-0 Word Offset | Name | Bitfields / Purpose |
| :---: | :--- | :--- |
| `0, 4, 8, 12` | **`PLANE-MASK-0..3`** | 32-bit per-bitplane write mask for DP process `0..3` (`0xFFFFFFFF` = all planes writable; initialized to `-1` by `SETUP-DPS`) |
| `1, 5, 9, 13` | **`DP-ALU-0..3`** | `<7:0>` `DP-ALU-FUNCTION` (3-arg ALU truth table: `<3:0>` for mask=1, `<7:4>` for mask=0; `0x55` = `TV:ALU-SETA` = `(3-arg-alu 5)`!), `<13>` `FOLDED` (`1` = folded 32-bit DP mode) |
| `2, 6, 10, 14` | **`FILL-DATA-A-0..3`** | Foreground ("1-bit") 32-bit fill color for process `0..3` (`fill-data-1-loc` in `photon.lisp:592`) |
| `3, 7, 11, 15` | **`FILL-DATA-B-0..3`** | Background ("0-bit") 32-bit fill color for process `0..3` (`fill-data-0-loc` in `photon.lisp:595`) |
| `16`, `20` | `DRAW-DATA-INCREMENT-8-BIT` / `-16-BIT` | Auto-increment step for sequential draw data |
| `22` | **`DP-CONFIGURATION`** | `<2:0>` `BITPLANE` (or `<4:0>` plane ID: `component * 8 + i`), `<5>` `REGISTER-READ-ENABLE`, `<6>` `DPS-PER-BOARD` (`0` = `4-DPS`, `1` = `8-DPS`), `<15:8>` `WRITE-ENABLES` (8-bit one-hot mask `1 << i` selecting which of the 8 DPs accepts the config write; `SETUP-DPS` in `photon-operations.ibin:1867–1954`) |
| `23` | `DRAW-DATA-CONTROL` | DP draw-data pipeline control (`TBD` individual bits) |
| `24`, `28` | `DRAW-DATA-8-BIT` / `-16-BIT` | Direct draw-data FIFO/latch ports |
| `30`, `31` | `SOURCE-SHIFT-CONTROL` / `MASK-SHIFT-CONTROL` | Barrel-shifter alignment controls for hardware BITBLT (`TBD` exact bit layout) |
| `0x00080000` | **`FILL-EXPAND`** | 1-bit-to-pixel write window: each `1` bit writes `FILL-DATA-A`, each `0` bit writes `FILL-DATA-B` through `DP-ALU` & `PLANE-MASK` |
| `0x00100000` | **`FILL-MASK`** | 1-bit masked write window: each `1` bit writes `FILL-DATA-A` through `DP-ALU` & `PLANE-MASK`; `0` bits leave destination unmodified |
| `0x00180000` | **`FILL-INVERSE`** | Inverted-mask write window: each `0` bit writes `FILL-DATA-A` (or `FILL-DATA-B`), `1` bits leave destination unmodified (`TBD` exact polarity vs `FILL-MASK` in Genera `color-raster` callers) |

> **ALU Encoding (`interface-routines.ibin:188–208`)**:
> - `2-ARG-ALU (alu3)` = `(ldb (byte 4 0) alu3)` (4-bit Genera `TV:ALU-*` boolean truth table: `TV:ALU-SETA = 5`, `TV:ALU-XOR = 6`, `TV:ALU-IOR = 7`, `TV:ALU-ANDCA = 2`, etc.).
> - `3-ARG-ALU (alu2)` = `(dpb alu2 (byte 4 4) alu2)` — duplicates the 4-bit boolean op into both nibbles `<7:4>` and `<3:0>` (e.g., `TV:ALU-SETA = 5` → `0x55`, written to `DP-ALU-0..3` by `SETUP-DPS`).
> - `FOLDED-3-ARG-ALU (alu2)` = `(dpb 1 (byte 1 13) (3-arg-alu alu2))` — sets bit `13` (`FOLDED = 1`) along with the duplicated ALU nibbles (`0x2055` for `TV:ALU-SETA`).

### 4.7 VRAM Addressing Modes (`basic.ibin`, `photon.lisp`)

From `(FLAVOR:METHOD GET-MODE-ADDRESS FRAMEBUFFER)` and `GET-FRAMEBUFFER-ARRAY` (`basic.ibin:663–921`), combined with `MAKE-VME-ARRAY` (`xl-io.ibin:521–563`) and `photon.lisp:773–826`:

| Mode Symbol | `ADDRESS-MODE` | Valid `plane-select` | Offset Within Segment (`word`) | Element Size (`MAKE-VME-ARRAY`) | Addressing Notes |
| :--- | :---: | :---: | :--- | :---: | :--- |
| `PLANE` | `11` (`#o13`) | `0..31` | `plane-select << 19` (`512 KW` / plane) | `1`-bit (`(unsigned-byte 1)`) | 32 bitplanes × 512 KW = 16 MW = 16M pixels × 1 bit per plane (bitplane `0` is at offset `0`; used by `framethrower-ccu-console`) |
| `2-BIT` / `2B-PACKED` | `3` | `0..15` | `plane-select << 20` (`1 MW` / pair) | `2`-bit | 16 pairs of 2-bit slices |
| `4-BIT` / `4B-PACKED` | `2` | `0..7` | `plane-select << 21` (`2 MW` / nibble) | `4`-bit | 8 nibble groups |
| `8-BIT` / `PACKED` / `8B-PACKED` | `1` | `0..3` (R/G/B/A) | `plane-select << 22` (`4 MW` / comp.) | `8`-bit (`(unsigned-byte 8)`) | 4 components × 4 MW (`16 MB` stride between R, G, B, A planes in `photon.lisp:787`) |
| `16-BIT` / `16B-PACKED` | `0` | `0..1` | `plane-select << 23` (`8 MW` / half) | `16`-bit | 2 × 16-bit halves |
| `PIXEL` | `4` | `0` | `0` | `32`-bit (`fixnum`) | Full 32-bit RGBA pixel per VME word (`<7:0>` R, `<15:8>` G, `<23:16>` B, `<31:24>` A) |
| `LOGICAL-PIXEL` | `1` (1-board) / `4` (multi) | `0` | `0` | `8`-bit (1-board) / `32`-bit (multi) | Alias: maps to `8-BIT` when `number-of-photons == 1`, else `PIXEL` |
| `FILL-EXPAND` / `-MASK` / `-INVERSE` | `13..15` (via Mode 0) | `0` | `0x80000` / `0x100000` / `0x180000` | `1`-bit (or `4`-bit) | Located inside `MODE-0` (`FILL/DP-ACCESS = 1`); length = `(FRAMEBUFFER-WORD-LENGTH) >> 5` |

> **Pixel Order & Row Span**:
> - In `8-BIT` / `PIXEL` modes, pixels are laid out linearly in row-major order with a power-of-two / aligned **row span** computed by `FT::SPAN-FOR-WIDTH` (typically **`2048`** pixels for `1280×1024`, or `1024` for `640×480` / NTSC; `INITIALIZE-SCREEN` defaults span to `0x800` = `2048` if unfolded, `0x800 << 2` = `8192` bytes).
> - In `PLANE` mode (1-bit per pixel), each 32-bit VME word packs 32 horizontal pixels (**LSB-first**, matching Ivory `art-1b` bit-array order with `:shuffle :none`).

### 4.8 Microcode Memory (`MICROCODE-BANK-0` & `MICROCODE-BANK-1`)

Confirmed from `(FLAVOR:METHOD WRITE-MEMORY BOARD)` and `READ-MEMORY` (`basic.ibin:1555–1754`):
- Photon microcode words are **56 bits wide**.
- Writing word `W` to `MICROCODE-MEMORY` at micro-address `addr`:
  - `MICROCODE-BANK-0 + addr` (`+0x00880000 + addr`) ← `(ldb (byte 32 0) W)` (bits `<31:0>`).
  - `MICROCODE-BANK-1 + addr` (`+0x008C0000 + addr`) ← `(ldb (byte 24 32) W)` (bits `<55:32>` in `<23:0>`).
- Reading `MICROCODE-MEMORY` at `addr` reassembles `(dpb (read bank-1) (byte 24 32) (read bank-0))`.
- The microcode store spans at least `32 KW` (`0x0000..0x7FFF`): `i328-framethrower.sync.~1~` loads sync vectors at `0x0000` (358 words) and `0x7F84` (`32644`, 60 words).

### 4.9 Scratchpad Memory Map (`+0x00800000`)

Extracted verbatim from `command-queue.ibin` (`DEFCONSTANT` forms in `command-queue-forms.txt`):

| Word Offset (Hex) | Constant Name | Size (Words) | Purpose |
| :---: | :--- | :---: | :--- |
| `0x0000..0x0FFF` | **`*FPU-SCRATCH*`** | `4096` | Floating-point coprocessor scratch / transformation matrices |
| `0x1000..0x17FF` | **`*BIT-QUEUE*`** | `2048` | **Block Index Table (BIT)** video scanout descriptors (10-word `VIDEO-BLOCK` structs, §7) |
| `0x1800..0x1FFF` | **`*VERTICAL-QUEUE*`** | `2048` | Vertical-blank synchronized command queue (`VERTICAL-QUEUE-START..END`) |
| `0x2000..0x401B` | **`*MAIN-QUEUE*`** | `8220` | **Primary ASQ command ring buffer** (`MAIN-QUEUE-START` = `0x2000`, `MAIN-QUEUE-END` = `0x401B`) |
| `0x401C..0x403B` | **`*REGISTER-SAVE-RESTORE*`** | `32` | ASQ context-switch register save area (`R0..R31`) |
| `0x403C` | **`*RETURN-VALUE-POINTER*`** | `1` | Pointer to ASQ command return values |
| `0x403D` | **`*FRAME-POINTER*`** | `1` | **ASQ consumer pointer** into `*MAIN-QUEUE*` (polled by host for idle / flow control!) |
| `0x403E` | **`*VERTICAL-FRAME-POINTER*`** | `1` | ASQ consumer pointer into `*VERTICAL-QUEUE*` |
| `0x403F` | **`*BIT-FRAME-POINTER*`** | `1` | **Active BIT head pointer** (`<14:0>` = scratchpad address of current `VIDEO-BLOCK`) |
| `0x4040..0x4052` | **`*FRAMEGRAB-SCRATCH*`** | `19` | Framegrabber microcode scratch variables |
| `0x4053` | **`*FRAMEGRAB-ABORT*`** | `1` | Non-zero signals ASQ to abort active framegrab (`%FRAMEGRAB-ABORT`) |
| `0x4054..0x4055` | **`*DIAGNOSTIC-0*` / `-1*`** | `2` | Microcode diagnostic mailboxes |
| `0x4056..0x4059` | **`*SPARE*`** | `4` | Reserved |
| `0x405A` | **`*ERROR-FLAG*`** | `1` | Non-zero indicates microcode-detected fault (`1` = PC error, `2` = STACK error; `%DESCRIBE-STATE`) |
| `0x405B` | **`*ERROR-PC*`** | `1` | Faulting ASQ microcode PC when `*ERROR-FLAG*` ≠ `0` |
| `0x405C+` | **`*USER-SCRATCH*`** | — | User/extended scratchpad area (up to 32 KW `0x7FFF` bus window) |

---

## 5. Analog Video Processor (AVP) Register Maps

FrameThrower supports three optional AVP board variants for broadcast/HDTV video input (framegrabbing) and sync generation. All definitions below are extracted verbatim from `genera-original/sys.sct/color/framethrower/avp-hardware.ibin.~13~` and `avp-operations.ibin.~12~`.

### 5.1 `NTSC/PAL-AVP` (Part Number `0x00029B83`)

| Local Word Offset | Register / Memory | Bitfields / Notes |
| :---: | :--- | :--- |
| `0x00800000` | **`SYNC-SEQUENCER-BANK-0`** | Sync sequencer microcode bank 0 (default base returned by `GET-BASE-ADDRESS`) |
| `0x00801000` | **`SYNC-SEQUENCER-BANK-1`** | Sync sequencer microcode bank 1 |
| `0x00840000` | **`ID-PROM`** | 32-word ID PROM (`PN = 0x00029B83`) |
| `0x00840300` | **`MAIN-CONTROL`** | Shared FrameThrower board control (`SYSTEM-SIZE<7:5>`, `GLOBAL-ACCESS-ENA<12>`, `RUN<18>`, `INTERRUPT<19>`) |
| `0x00840320` | **`AVP-CONTROL`** | `<0>` `DVC-OUTPUT-ENABLE`, `<1>` `GRAB-TRIGGER-ENABLE`, `<2>` `SYNC-SOURCE`, `<3>` `GENLOCK-ENABLE`, `<7:4>` video input/sync control (`INITIALIZE-BOARD` sets `DVC-OUTPUT-ENABLE=0`, `GRAB-TRIGGER-ENABLE=1`) |
| `0x00840340` | **`VIDEO-BACKTIMING`** | `<7:0>` `FINE`, `<18:9>` `COARSE` |
| `0x00840360` | **`VIDEO-PROCESSOR-ADDRESS`** | Indirect address port for onboard analog video processor / LUTs |
| `0x00840361` | **`VIDEO-PROCESSOR-DATA`** | Indirect data port for onboard LUTs (`LOOK-UP-TABLE-DATA`, `FILL-LOOK-UP-TABLE`) and calibration (`SYNC-LEVEL`, `SYNC-STRIP-SOURCE`, `DIGITIZE-SOURCE`) |
| `0x00840362` | **`VIDEO-PROCESSOR-COMMAND`** | Command / strobe register for analog video processor |

### 5.2 `601-AVP` (CCIR-601 Digital Interface, Part Number `0x00029B9F`)

| Local Word Offset | Register / Memory | Purpose |
| :---: | :--- | :--- |
| `0x00800040` | `RGB-STATIC-PAGE` | Static LUT page select for RGB output path |
| `0x00800080` | `601-STATIC-PAGE` | Static LUT page select for CCIR-601 path |
| `0x008000C0` | `LUT-PAGE-POINTER` | Active lookup-table page pointer |
| `0x00800100` | `RGB-TO-601-CONSTANT` | Color-space conversion constant (RGB → YCbCr 601) |
| `0x00800120` | `601-TO-RGB-CONSTANT` | Color-space conversion constant (YCbCr 601 → RGB) |
| `0x00840000` | **`ID-PROM`** | 32-word ID PROM (`PN = 0x00029B9F`) |
| `0x00840300` | **`MAIN-CONTROL`** | Standard FrameThrower board control |
| `0x00840320` | **`AVP-CONTROL`** | DVC output enable, sync/grab controls |
| `0x00840340` | `STATIC-K` | Static keying constant |
| `0x00840360` | `VIDEO-CONTROL` | CCIR-601 timing/format control (`:NTSC` / `:PAL` via `SET-OUTPUT-SYNC`) |
| `0x00840380` | `RETURNED-K` | Returned key value (RO) |
| `0x008403A0` | `PSEUDO-RETURNED-K` | Pseudo-returned key value |
| `0x00880000` | `601-LUT` | CCIR-601 color-space / gamma lookup table RAM |
| `0x008C0000` | `RGB-LUT` | RGB lookup table RAM |

### 5.3 `UNIVERSAL-AVP` (HDTV / High-Res Analog, Part Number `0x00029BA5`)

| Local Word Offset | Register / Memory | Purpose |
| :---: | :--- | :--- |
| `0x00800000` / `0x00801000` | `SYNC-SEQUENCER-LOW-BANK-1` / `-2` | Dual-bank sync sequencer RAM (low half) |
| `0x00802000` / `0x00803000` | `SYNC-SEQUENCER-HIGH-BANK-1` / `-2` | Dual-bank sync sequencer RAM (high half) |
| `0x00840000` | **`ID-PROM`** | 32-word ID PROM (`PN = 0x00029BA5`) |
| `0x00840300` | **`MAIN-CONTROL`** | Standard FrameThrower board control |
| `0x00840320` | **`AVP-CONTROL`** | DVC output enable, HDTV/bilevel sync controls |
| `0x00840340` | **`VIDEO-BACKTIMING`** | Fine/coarse video backtiming |
| `0x00840362` | **`VIDEO-PROCESSOR-CONTROL`** | Analog front-end / clamp / gain control |
| `0x00840400` | **`LOOKUP-TABLES`** | Input digitization lookup tables |

> **Emulator Note**: For workstation color graphics (Milestones 4a/4b/4c), **no AVP board is required** — Genera checks `(broadcast-framegrabber fb)`, `(universal-framegrabber fb)`, and `(601-interface/framegrabber fb)` and cleanly skips AVP initialization when none are probed.

---

## 6. Microcode & Sync Program Formats

### 6.1 IFEP Sync File (`genera-original/sys.sct/ifep/i328-framethrower.sync.~1~`)

Unbinning `i328-framethrower.sync.~1~` (4,990 bytes) with `tools/ivasm/` reveals that it is a **standard Genera Ivory FASL v5 data container** (`BIN-OP-FORMAT-VERSION 5`, 0 compiled functions, 17/17 round-trip verified):

```lisp
;; Decoded structure of ifep/i328-framethrower.sync.~1~
Format-Version: 2
Profiles: (
  (1 "Sony" "Sony 1280x1024 CADBuffer"
     ;; 1. Dual-bank ASQ sync microcode segments:
     ((bank-0-words-at-0     [358 32-bit words]  bank-0-words-at-#x7F84 [60 words])
      (bank-1-words-at-0     [358 32-bit words]  bank-1-words-at-#x7F84 [60 words]))
     ;; 2. Scratchpad initialization vectors:
     ((#x2000 (#x800000CE))                                         ; *MAIN-QUEUE*
      (#x1000 (#xB0000000 256 318 0 0 0 2 128 1072 #x1000)))        ; *BIT-QUEUE* 10-word VIDEO-BLOCK
     ;; 3. Video PLL / clock parameters:
     (63657 3 27 20))                                               ; HSYNC=63.657 kHz, clkdiv=3 (/1), 2h-elim=27, hpulse=20
  (0 "None")
)
Trailing-Checksum: #xA586 (16-bit)
```

Notice how the scratchpad initialization vector at `#x1000` is literally a 10-word `VIDEO-BLOCK` (§7.1) configured for `1280×1024` (`LINE-LENGTH = 1280/4 - 2 = 318`, `PLANE` mode `#xB0000000`, `MAP-MODE = 128` = `FOLDED-MODE`, self-looping to `#x1000`), and the video timing tuple `(63657, 3, 27, 20)` programs `SET-FREE-RUN-HSYNC`, `PIXEL-CLOCK-DIVISOR = /1`, and the `2H-ELIM`/`HPULSE` EEPOTs!

### 6.2 Genera Microload Container (`microload-74.ibin`)

`genera-original/sys.sct/color/framethrower/microload-74.ibin.~1~` (1,873,240 bytes) is likewise a **Genera Ivory FASL v5 data container** (`22,203` FASL table entries, 0 compiled functions) containing a list of **344 microcode records**:

| Category | Records | Notes |
| :--- | :---: | :--- |
| `Photon-Sync-Microcode` | 62 | Per-monitor / per-standard Photon sync programs |
| `NTSC/PAL-AVP-Sync-Microcode` | 8 | Broadcast AVP sync programs |
| `Universal-AVP-Sync-Microcode` | 4 | HDTV / high-res AVP sync programs |
| `Photon-Main-Microcode` | 2 | Main ASQ executive & graphics microcode (`rev-1` and `rev-2`, version 85) |
| `Photon-FPU-Microcode` | 20 | Optional FPU daughterboard microcode |
| `Photon-Main-Diagnostics` | 248 | Hardware diagnostic routines (accounts for most of the 1.87 MB file) |

Each record begins with a packed 32-bit `ULOAD-RECORD-ID-NUMBER` (`basic.ibin:1894–1903`):
- `<31:28>` = `%%ULOAD-ID-MICROLOAD-CATEGORY` (4 bits)
- `<27:24>` = `%%ULOAD-ID-MICROCODE-HARDWARE` (4 bits)
- `<23:21>` = `%%ULOAD-ID-HARDWARE-VERSION` (3 bits: `1` or `2`)
- `<20:13>` = `%%ULOAD-ID-SYNC-PROGRAM-ID` (8 bits)

The record payload is a list of **8 microload bytecode opcodes** executed by `INTERPRET-MICROLOAD-RECORDS` (`xl-io.ibin:1974–2145`):

| Opcode | Constant Name | Payload Format | Action |
| :---: | :--- | :--- | :--- |
| `0` | `%ULOAD-OP-WRITE-BLOCK` | `(0 offset word0 word1 ...)` | Sequential 32-bit VME block writes starting at `base + offset` |
| `1` | `%ULOAD-OP-LOG-OR` | `(1 offset mask0 mask1 ...)` | Read-modify-write `mem[base+off+i] \|= mask[i]` |
| `2` | `%ULOAD-OP-LOG-AND` | `(2 offset mask0 mask1 ...)` | Read-modify-write `mem[base+off+i] &= mask[i]` |
| `3` | `%ULOAD-OP-FILL-INCREMENTING` | `(3 count offset off-inc data data-inc)` | Loop `count` times writing `data += data-inc` at `offset += off-inc` |
| `4` | `%ULOAD-OP-CLOCK-SERIALLY` | `(4 ck-o da-o da-v dbit cbit deass bcount del)` | Bit-bang `bcount` serial bits with microsecond clock delay `del` |
| `5` | `%ULOAD-OP-FEP-INFO-DATA` | `(5 ...)` | Metadata for IFEP sync generator (ignored by Genera loader) |
| `6` | `%ULOAD-OP-STRUCTURE-TITLE` | `(6 "title-string")` | Begins a named symbol section (`FT:<title>`) for the returned map |
| `7` | `%ULOAD-OP-STRUCTURE-VARIABLE` | `(7 "name" address)` | Binds `FT:<name>`'s `:MICROCODE-ADDRESS` property to `address` |

### 6.3 Supported Sync Programs & Display Resolutions (`sync/*.lisp*`)

From `genera-original/sys.sct/color/framethrower/sync/{cadbuffer,ntsc,pal,hdtv,misc}.lisp*`:

| Source File | Sync Program Name(s) | Active Resolution | Scan / Rate | Pixel Clock / Divisor |
| :--- | :--- | :--- | :--- | :--- |
| `cadbuffer.lisp.~4~` | `:1280X1024-60` (Sony CADBuffer), `:CADBUFFER-GENLOCK`, `:1280X1024-72`, `:1152X900-66` | `1280×1024`, `1152×900` | Progressive 60 Hz / 72 Hz / 66 Hz | ~108–125 MHz (`/1`, `63.657 kHz` HSYNC for Sony 60 Hz) |
| `ntsc.lisp.~16~` | `:NTSC`, `:NTSC-4X3`, `:NTSC-NON-INTERLACED`, `:RS-170`, `:RS-170-NON-INTERLACED` | `640×486` / `756×486` (4:3) / `640×243` | Interlaced 59.94 Hz (or 60 Hz NI) | 12.27–14.32 MHz (`/8` or `/4`) |
| `pal.lisp.~8~` | `:PAL`, `:PAL-4X3`, `:PAL-NON-INTERLACED`, `:CCIR-601-PAL` | `768×576` / `720×576` | Interlaced 50 Hz (or 50 Hz NI) | 13.5–14.75 MHz (`/8`) |
| `hdtv.lisp.~7~` | `:HDTV-1125`, `:HDTV-1250`, `:HDTV-BILEVEL` | `1920×1035`, `1920×1080`, `1920×1152` | Interlaced 60 Hz / 50 Hz | ~74.25 MHz (`/1` or `/2`) |
| `misc.lisp.~7~` | `:1024X768-60`, `:1024X800`, `:1024X1024`, `:640X480-60` (VGA), `:512X512` | `1024×768`, `1024×1024`, `640×480`, `512×512` | Progressive 60 Hz | Various (`/1`, `/2`, `/4`) |

---

## 7. Block Index Table (BIT) Video Scanout Architecture

Rather than scanning out a single fixed rectangular region, Photon's video sync microcode walks a **circular linked list of 10-word `VIDEO-BLOCK` descriptors** in `*BIT-QUEUE*` (`0x1000..0x17FF`), allowing split-screen views, per-band color maps, independent pan/zoom, and tear-free double-buffered screen reconfiguration (`screen.ibin`).

### 7.1 10-Word `VIDEO-BLOCK` Layout (`WRITE-BLOCK`, `screen.ibin:861–950`)

Each `VIDEO-BLOCK` occupies 10 consecutive 32-bit words in Scratchpad memory:

| Word Offset | Slot Name | Encoding / Verified Example (`i328-framethrower.sync.~1~`) |
| :---: | :--- | :--- |
| `+0` | `VIDEO-ADDRESS` | `<31:28>` = `ADDRESS-MODE` (e.g., `0xB` = `PLANE`, `0x1` = `8-BIT`, `0x4` = `PIXEL`), `<27:0>` = VRAM start address (example: `0xB0000000`) |
| `+1` | `VIDEO-ADDRESS-INCREMENT` | VRAM address increment per displayed scanline (example: `256` = `0x100`) |
| `+2` | `LINE-LENGTH` | Value loaded into `LINE-LENGTH-0/1`: `(pixel-viewing-width >> 2) - 2` (folded) or `(width >> 4) - 2` (unfolded) (example: `318` for `1280` px) |
| `+3` | `LINE-START` | Value loaded into `LINE-START-0/1` (`-1` for black/blank blocks from `MAKE-BLACK-BLOCK`) |
| `+4` | `PAN` | Horizontal fine pan (`<4:0>`, loaded into `PAN`) |
| `+5` | `X-ZOOM` | Horizontal zoom − 1 (`<7:0>`, loaded into `ZOOM`) |
| `+6` | `Y-ZOOM` | Vertical line repeat count (`1` = normal, `2` = 2×/folded-interlace; example: `2`) |
| `+7` | `MAP-MODE` | `<7:0>` = `VDP-CONTROL-2`, `<11:8>` = `VDP-CONTROL-3<3:0>` (encoded by `ENCODE-MAP-MODE`; example: `0x80` = `FOLDED-MODE`) |
| `+8` | `NUMBER-OF-LINES` | Number of scanlines rendered by this block (example: `1072`) |
| `+9` | `NEXT-BLOCK-ADDRESS` | `<14:0>` = scratchpad word address of next `VIDEO-BLOCK` (masked with `0x7FFF`; example: `0x1000` self-loop) |

### 7.2 Double-Buffered BIT Swapping (`WRITE-NEW-BIT`, `screen.ibin:1376–1515`)

1. The ASQ updates scratchpad word **`*BIT-FRAME-POINTER*` (`0x403F`)** with the scratchpad address (`<14:0>`) of the `VIDEO-BLOCK` currently being scanned out.
2. When `WRITE-NEW-BIT` builds a new screen layout, it allocates `10 × num-blocks` words in the unused half of `*BIT-QUEUE*` (`0x1000..0x17FF`), calls `BIT-POINTER` to verify that the active linked list does not overlap `[new-bit-ptr, new-last-word]`, writes the new 10-word blocks via `WRITE-BIT`, and atomically patches the `NEXT-BLOCK-ADDRESS` link pointer of the old tail block (at `bit-link-pointer`) to point to the new head block — switching cleanly on the next vertical retrace.
3. **Important Emulator Invariant**: `WRITE-NEW-BIT` loops reading `*BIT-FRAME-POINTER*` (`0x403F`) and following `word[+9] & 0x7FFF` pointers until the list cycles (`p <= last-p`)! During `INITIALIZE-SCREEN`, `*BIT-FRAME-POINTER*` must contain a valid address (or `0` before first `bit-link-pointer` is set) so `BIT-POINTER` does not infinite-loop over zeroed scratchpad!

### 7.3 `ENCODE-MAP-MODE` Bitfield Mapping (`screen.ibin:972–1176`)

| Mode Keyword | `VDP-CONTROL-2` (`<7:0>`) | `VDP-CONTROL-3` (`<11:8>`) |
| :--- | :--- | :--- |
| `:8-BIT` | `COLOR-MAP<1:0>` = segment `0..3` (or `ALTERNATE-MAP<5>=1`), `FOLDED-MODE<7>=0` | `0` |
| `:24-BIT` | `COLOR-MAP<1:0>` = segment `0..3` (or `ALTERNATE-MAP<5>=1`), `FOLDED-MODE<7>=1` | `0` |
| `:24-BIT-REPLACEMENT-OVERLAY` | `COLOR-MAP<1:0>` = `0..3`, `OVERLAY<3:2>` = `COMPARE` (`3`) or `0`, `ALTERNATE-REPLACEMENT<4>`, `FOLDED-MODE<7>=1` | `OVERLAY-R/G/B<2:0>`, `REPLACE-WHEN<3>` (`ZERO`/`NONZERO`) |
| `:24-BIT-TRANSPARENT-OVERLAY` | `OVERLAY<3:2>` = `ALPHA-7-6` (`1`) or `ALPHA-5-4` (`2`), `STENCIL-VISIBILITY-MODE<6>`, `FOLDED-MODE<7>=1` | `OVERLAY-R/G/B<2:0>`, `REPLACE-WHEN<3>` |

---

## 8. ASQ Command-Queue Protocol (`*MAIN-QUEUE*`)

All asynchronous graphics, sync control, and FPU operations communicate with the Photon ASQ through a lock-free single-producer / single-consumer ring buffer in **Scratchpad Memory** (`command-queue.ibin`, `interface-routines.ibin`, `initialization.ibin`).

### 8.1 Ring-Buffer Geometry & Synchronization Protocol

- **Buffer Bounds**: `MAIN-QUEUE-START = 0x2000` .. `MAIN-QUEUE-END = 0x401B` (`8,220` words).
- **Consumer Pointer (ASQ → Host)**: Scratchpad word **`*FRAME-POINTER*` (`0x403D`)** holds the scratchpad address of the command word the ASQ is currently executing or waiting on.
- **Producer Pointer (Host-local)**: `QUEUED-FRAME-POINTER` (starts at `0x2000`).
- **Idle Condition (`MICROCODE-DONE?`, `WAIT-UNTIL-MICROCODE-DONE`)**: The ASQ is idle when `scratchpad[0x403D] == QUEUED-FRAME-POINTER`. At that address sits the sentinel opcode **`*EXECUTE-WAIT` (`1`)**, on which the ASQ spins without advancing `*FRAME-POINTER*`.

#### Enqueueing a Command Frame (`ALLOCATE-FRAME`, `PUSH-FRAME-SELF`, `ACTIVATE-FRAME`)

To submit a command of `N` total words (`1` opcode word + `N − 1` argument words):

1. **Ring-Buffer Wrap (`ALLOCATE-FRAME`)**: If `QFP + N >= 0x401B`:
   - Wait (with 20-second timeout) until `0x2000 < FP <= QFP` (confirming the start of the ring is free).
   - Write `*EXECUTE-WAIT` (`1`) to `scratchpad[0x2000]`.
   - Write `0x2000` (`MAIN-QUEUE-START`) to `scratchpad[QFP + 1]`.
   - Overwrite `scratchpad[QFP]` with **`*EXECUTE-INDIRECT` (`2`)** — the ASQ sees opcode `2`, jumps its `*FRAME-POINTER*` to `scratchpad[QFP + 1]` (`0x2000`), and parks on the `*EXECUTE-WAIT` (`1`) sentinel there.
   - Set `QFP = 0x2000`.
2. **Free-Space Check**: Wait until either `FP <= QFP` (no wrap hazard) or `(FP - QFP) > N`.
3. **Write Arguments & Trailing Sentinel**:
   - Write argument words `arg[0] .. arg[N-2]` into `scratchpad[QFP + 1 .. QFP + N - 1]` (using Ivory `BAR2` `%BLOCK-WRITE` in compiled `PUSH-FRAME-SELF` callers).
   - Write trailing sentinel **`*EXECUTE-WAIT` (`1`)** into **`scratchpad[QFP + N]`**.
4. **Atomic Activation (`ACTIVATE-FRAME`)**:
   - Inside `SYS:WITHOUT-ABORTS`, overwrite **`scratchpad[QFP]`** (which previously held `*EXECUTE-WAIT = 1`) with the 32-bit **command opcode** (`0..288` from `*UCODE-EXTERNALS*`)!
   - Update `QFP = QFP + N`.
5. **Extended / Array Arguments (`PUSH-DATA-ARRAY`)**: Variable-length arrays (e.g., string glyph lists, lookup tables, polygon vertices) are copied inline into the ring buffer ahead of the trailing `*EXECUTE-WAIT`, with the frame argument holding the scratchpad word address of the copied array.
6. **Return Values (`PUSH-FRAME` with `number-of-output-values > 0`)**: The host spins until `FP == QFP` (command finished), then reads `number-of-output-values` consecutive 32-bit words back from the reserved output slots at the end of the frame (`command-queue.ibin:847–872`).

```text
Before activation (ASQ parked on QFP):
  [QFP + 0]: 0x00000001  (*EXECUTE-WAIT)  <-- *FRAME-POINTER* (0x403D) spins here
  [QFP + 1]: arg 0
  ...
  [QFP + N-1]: arg N-2
  [QFP + N]: 0x00000001  (*EXECUTE-WAIT)  <-- new sentinel written first!

Activation (single atomic 32-bit VME write to global scratchpad):
  [QFP + 0] <- opcode    (e.g., 11 = *DRAW-RECTANGLE)
  Host advances QFP <- QFP + N

ASQ execution:
  Reads opcode & args[0..N-2], executes operation, advances *FRAME-POINTER* <- QFP + N,
  sees 0x00000001 (*EXECUTE-WAIT), and parks idle!
```

### 8.2 Verified Core Command Packet Layouts

Disassembled directly from `initialization.ibin` and `interface-routines.ibin`:

| Opcode | Entry-Point Constant | Frame Size | Argument Word Layout (`[+1 .. +N-1]`) & Behavior |
| :---: | :--- | :---: | :--- |
| `0` | `*RESET` | — | Microcode reset entry point (PC `0` after `START-UCODE-FROM-0`) |
| `1` | `*EXECUTE-WAIT` | `1` (sentinel) | ASQ parks without advancing `*FRAME-POINTER*` until word is overwritten |
| `2` | `*EXECUTE-INDIRECT` | `2` | `[+1]` = `target_addr` (`0x2000` on wrap); sets `*FRAME-POINTER* = target_addr` |
| `3` | `*SYNC-INTR-INIT` | `2` | `[+1]` = sync microcode entry address (`:MICROCODE-ADDRESS`); starts video sync timer/interrupt & clears `VIDEO-CONFIGURATION.SOFT-SPARE` (`bit 14`) (`initialization.ibin:1774–1790`) |
| `4..6` | `*INTERBOARD-TEST*` | `2` | `[+1]` = scratchpad word address; transfers interboard P3 test patterns across Photon slots `0..3` (`initialization.ibin`, `TEST-INTERBOARD` / `CHECK-INTERBOARD-BUS`) |
| `7` | `*WAIT-FOR-VERTICAL-RISING-EDGE` | `1` | No args; stalls ASQ until rising edge of vertical retrace (`WAIT-FOR-VERTICAL-RETRACE :START T`, `interface-routines.ibin:136`) |
| `8` | `*WAIT-FOR-VERTICAL-ON` | `1` | No args; stalls ASQ until vertical retrace active (`WAIT-FOR-VERTICAL-RETRACE :START NIL`, `interface-routines.ibin:61`) |
| `9` | `*DRAW-LINE-UNFOLDED` | `10` | `[+1]`=`x1`, `[+2]`=`y1`, `[+3]`=`x2`, `[+4]`=`y2`, `[+5]`=`color`, `[+6]`=`span`, `[+7]`=`3-arg-alu`, `[+8]`=`mask`, `[+9]`=`draw-endpoint (0/1)` (`interface-routines.ibin:477–538`) |
| `10` | `*DRAW-LINE-FOLDED` | `10` | Same 9 args as opcode `9`, except `[+7]`=`2-arg-alu` (`alu & 0xF`) for folded 1-board mode (`interface-routines.ibin:375–435`) |
| `11` | `*DRAW-RECTANGLE` | `9` | `[+1]`=`phys-width` (`w << pixel-to-phys-lsh`), `[+2]`=`height`, `[+3]`=`phys-x`, `[+4]`=`phys-y`, `[+5]`=`color` (replicated 4× for 8-bit), `[+6]`=`phys-span`, `[+7]`=`alu` (`folded-3-arg-alu` if folded else `3-arg-alu`), `[+8]`=`mask` (`interface-routines.ibin:2015–2079`) |
| `12`, `255..256` | `*DRAW-TRIANGLE`, `*ADD-TRIANGLE-{FOLDED,UNFOLDED}` | `28` | `[+4/+5]`=`x2/y2`, `[+9/+10]`=`x3/y3`, `[+11]`=`color`, `[+12]`=`alu`, `[+13]`=`mask`, `[+14]`=`span`, `[+15/+16]`=`x1/y1`, `[+19..+22]`=`clip_xmin/xmax/ymin/ymax` (`interface-routines.ibin`, `vme_framethrower.c`) |
| `13`, `267` | `*BITBLT`, `*ADD-BITBLT` | `18` | `[+1]`=`alu`, `[+2]`=`w`, `[+3..+8]`=`sx/sy/mx/my/dx/dy`, `[+9]`=`h`, `[+10]`=`d_span`, `[+11]`=`mask`, `[+12..+15]`=`s_w/s_h/s_phase_x/s_phase_y`, `[+16..+17]`=`m_span/s_span` (`interface-routines.ibin:3701`) |
| `14` | `*INTERBOARD-MOVE` | `11` | Authentic 11-word P3 inter-board copy between Photon boards (`interface-routines.ibin`, `INTERBOARD-BITBLT-STEP`) |
| `15..16`, `261..262` | `*BITBLT-CHAR*`, `*ADD-CHAR*` | `8` | `[+1]`=`alu`, `[+2]`=`s_loc`, `[+3]`=`d_loc`, `[+4]`=`height`, `[+5]`=`span`, `[+6]`=`mask`, `[+7]`=`color` (`interface-routines.ibin:4882`) |
| `17..18`, `263..264` | `*BITBLT-STIPPLE*`, `*ADD-STIPPLE*` | `16` | `[+1..+4]`=`s_loc/d_loc/w/h`, `[+5]`=`color_a`, `[+6]`=`alu`, `[+7]`=`stipple_mode` (`13`=EXPAND, `14`=MASK, `15`=INVERSE), `[+8]`=`color_b`, `[+9..+12]`=`s_w/s_h/s_phase_x/s_phase_y`, `[+13..+15]`=`s_span/d_span/mask` (`interface-routines.ibin:5456`) |
| `19..20`, `265..266` | `*DRAW-STRING*`, `*ADD-STRING*` | `12` + array | `[+1..+3]`=`alu/mask/color`, `[+4..+7]`=`s_origin/d_loc/s_span/d_span`, `[+8..+10]`=`char_space/char_height/n_chars`, `[+11]`=`str_ptr` (inline `PUSH-DATA-ARRAY`, `interface-routines.ibin:6212`) |
| `251..254`, `275..278` | `*DRAW-CIRCLE*`, `*ADD-CIRCLE*` | `12` | `[+1..+3]`=`alu/mask/color`, `[+4..+7]`=`cx/cy/radius/span`, `[+8..+11]`=`clip_l/t/r/b` (outline & filled, folded & unfolded) |

### 8.3 Complete `*UCODE-EXTERNALS*` Entry-Point Catalog (`0..288`)

`command-queue.ibin` defines **289** ASQ microcode entry points (`0..288`), grouped by subsystem:

| Index Range | Subsystem | Representative Opcodes |
| :---: | :--- | :--- |
| `0..8` | **Executive & Sync Control** | `0` `RESET`, `1` `EXECUTE-WAIT`, `2` `EXECUTE-INDIRECT`, `3` `SYNC-INTR-INIT`, `4..6` `INTERBOARD-TEST*`, `7` `WAIT-FOR-VERTICAL-RISING-EDGE`, `8` `WAIT-FOR-VERTICAL-ON` |
| `9..20` | **Core 2D Genera Window Drawing** | `9..10` `DRAW-LINE-*`, `11` `DRAW-RECTANGLE`, `12` `DRAW-TRIANGLE`, `13` `BITBLT`, `14` `INTERBOARD-MOVE`, `15..16` `BITBLT-CHAR*`, `17..18` `BITBLT-STIPPLE*`, `19..20` `DRAW-STRING*` |
| `21..35` | **LUT, Unpacking & Color Space** | `21..25` `{FOUR,THREE,SINGLE}-COMPONENT-LOOKUP-*`, `26..29` `UNPACKING-BITBLT-*` (`32→8`, `32→32`, `8→32`), `30..33` `IHS↔RGB-*`, `34..35` `SUBTRACTIVE/ADDITIVE-COLOR-MIXING` |
| `36..50` | **Image Filters & 2D Transforms** | `36..43` `{DIFFUSE,EDGE-FINDER,EXPAND,SHRINK}-FILTER-*`, `44..49` `TRANSFORM-*` / `SCALE-ALIASED*` / `ROTATE-AND-SCALE-*`, `50` `MAX-RGB-FOLDED` |
| `51..83` | **S-Paint Soft-Matte Compositing & Dither** | `51..74` `SOFT-MATTE-*` / `COMBINE-MATTE-*`, `75..83` `SCATTER-*` / `DITHER-*` / `MAKE-RANDOM*` |
| `84..90` | **3D Geometry & Framegrab Control** | `84..87,90` `GEOMETRY-{RECOMPUTE-NORMALS,DRAW-EDGES,DRAW-FACES}` / `BACKFACE-SLOTS`, `88..89` `ABORT/STOP-FRAMEGRAB` |
| `91..226` | **ASQ Hardware Register Access & Diagnostics** | `91..219` `READ/WRITE-*` for internal ASQ engines (Difference Engine, Address Generator, DP Address Generator, Framegrabber counters, Pixel Multiplier, Sync/Blank Timing, `SSR`/`TIM`/`IEA`/`IFA`/`PSR`/`ADR`/`AM`/`AL`, general registers `R0..R31` & `R28P..R31P`), `220..226` self-test & interboard test routines |
| `227..250` | **Shading, Framegrab, Z-Buffer & Filters** | `227..229,231..232,235` `SHADE-*`, `230` `START-FRAMEGRAB`, `233` `GEOMETRY-DRAW-OBJECT-ZBUFFERED-FOLDED`, `234` `GEOMETRY-CALCULATE-FACE-COLORS`, `236..250` 4-board/unfolded filter, dither, scatter & mosaic variants |
| `251..267` | **Circles & Additive 2D Drawing** | `251..254` `DRAW-CIRCLE{-OUTLINE,}-{FOLDED,UNFOLDED}`, `255..267` `ADD-{TRIANGLE,RECTANGLE,LINE,CHAR,STIPPLE,STRING,BITBLT}*` (plus `257..260` folded/unfolded) |
| `268..288` | **FPU Transforms, Additive Circles & RLE** | `268` `DRAW-RECTANGLE-4-BOARD-PACKED`, `269` `GEOMETRY-DRAW-OBJECT-ZBUFFERED-4-BOARDS`, `270..271,283..284,287` FPU transforms, `272..273` noise filter, `274` color-space conversion, `275..278` `ADD-CIRCLE*`, `279..280` `UNPACK-24`, `281..284` Coyne's transforms, `285..286` `RLD/RLE-4-BOARDS`, `287..288` `FAST-TRANSFORM*` |

> **Confirmed Photon Board Silicon BOM (`SYMBOLICS, INC. PHOTON CARD PCBA 170857`, `S/N 388`, Copyright 1990)**:
> Direct visual inspection of Peter Paine's archived high-resolution Photon board photograph (`photos/xl/DSC_7954-photon.jpg`, a Rev 1 board since `S/N 388 < 400`) confirms the exact physical chip architecture behind every register block below:
> - **ASQ Processor Core**: **`Weitek XL-8136`** (`080-GCD`, 32-bit Program Sequencing Unit / PSU) + **`Weitek XL-8137`** (`080-GCD`, 32-bit Integer Processing Unit / IPU, 36×32 register file `R0..R31` + `R28P..R31P`) + an empty **144-pin PGA socket** for the optional **`Weitek XL-3132` (`WTL 3132`)** Floating-Point Data Path.
> - **Custom Symbolics / LSI Logic ASICs**: **1× `PHOTON ASQ`** companion PGA (adjacent to `XL-8137`, implementing the Difference Engine, Address Generator, DP Address Generator, Pixel Multiplier, Framegrabber counters, and Sync/Blank Timing), **8× `L1A3686 PHOTON DP`** PGAs (2×4 array — 8 Drawing Processors), and **2× `L1A3707` (`P/N 116220`) `PHOTON VDP`** gold-lid PGAs (Video Display Processors).
> - **Video Output & Clocking**: **4× Brooktree `Bt462KG135`** 135 MHz 8-bit RAMDACs (matching `RAMDAC-CONTROL-0..3`'s 1024-entry primary + 256-entry alternate + 32-entry overlay LUT architecture) + **1× Brooktree `Bt438KC`** clock generator DIP, plus **4× WSI PLCC** companion devices near the sequencer/bus logic.

---

### 8.4 Decoded 56-Bit ASQ Microinstruction ISA (`Weitek XL-8136` + `XL-8137` + Photon Bank 1)

Combining the confirmed `Weitek XL-8136` / `XL-8137` silicon with Weitek's `XL-Series Overview` (Apr 1988) and `XL-8236` / `XL-8237` (Oct 1988) datasheets resolves the entire 56-bit dual-bank ASQ instruction format (`tools/ivasm/src/arch/framethrower/xl8000.lisp`, CLI `tools/ivasm/bin/ivasm disasm-asq`):

- **`MICROCODE-BANK-0` (`+0x00880000`, `<31:0>`)**: Standard **32-bit Weitek `XL-8136` (PSU) + `XL-8137` (IPU)** instruction word:
  - **Long format**: `bsr imm28` (`0001`), `sob imm24` (`0x01`), `br imm24` (`0x02`), `brp imm24` (`0x03`), and `0x00` intrasystem transfers (`push`/`pop`/`peek`, `rfi0`, `trap`, `mov ra <-> .tim/.ssr/.iea/.ifa/.brk/.ibr`, and `mov ra <->` external Photon ASQ registers).
  - **Short format**: Upper 8 bits (`<31:24>`) carry the `XL-8136` sequencer opcode (`cont 0x06`, `brc` short conditional branch `bf`/`bt 01 c imm5` and coprocessor `bfpf`/`bfpt` where `c=0` branches on false `cond=0` and `c=1` branches on true `cond=1`, `shbr 100 imm5`, `shsob 001 imm5`, `loop 0x07`, `endloop.f`/`endloop.t 0x08/0x0C` [and `endloop.fpf`/`endloop.fpt`] matching the same `c=0` false / `c=1` true polarity, `st 0x09`, **`bsrstk 0x0A`**, `ovneut 0x0B`, `rts 0x0D`, `brstkp 0x0E`, `ovneuti 0x0F`, `rfi1 0x04`, `revneut 0x05`, `ld 110 rd`, `ldc 111 rd`, `stc 101 rd`) executed in parallel with a 24-bit `XL-8137` operation (`<23:0>`: 3-address ALU, logical, field deposit/merge/extract, address generation, byte align, multiply/divide, `.psr`/`.adr`/`.am`/`.al`/`.flr`/`.sar`, and `swbank` swapping `r28..r31 <-> r28p..r31p`; canonical `NOP = 0xE00000`).
  - **Corpus & Diagnostic Validation**: Disassembling all **344 records** of `microload-74.ibin` (`153,198` total ASQ words — including `29,879` words / `378` symbols in Rev-2 `PHOTON-MAIN:%Default` and all **248 `PHOTON-DIAGNOSTICS:*` self-test routines**) plus `ifep/i328-framethrower.sync.~1~` (`418` words) yields **`0` unknown instructions (`100.0%` decoded)**. Cross-checking against Symbolics' own `XL-8136`/`XL-8137` hardware diagnostics (`Ucode-Cond-Bit-Test`, `Ext4-Interrupt-Test`, `Neut-Test`, `Overide-Neut-Test`, `Ucode-Ipu-Bits-Test`, `Ucode-Sequencer-Bits-{Short-Branch,Push-Pop}-Test`, `Difference-Engine-Test`, `Dp-Address-Generator-Dp-Regs-Test`) directly verified `brc`/`endloop` polarity (`c=0` false → `bf`/`endloop.f`, `c=1` true → `bt`/`endloop.t`), signed/one-extended `shbr`/`shsob` displacements, delay-slot neutralization (`ovneut`), Bresenham Difference Engine stepping (`Bank 1<17>`), and DP register read/write strobes (`Bank 1<1:0>` + `<16>`).
- **`MICROCODE-BANK-1` (`+0x008C0000`, `<23:0>`)**: 24-bit horizontal board/ASIC control word executed in parallel with Bank 0 (mapped via the 248 `PHOTON-DIAGNOSTICS:*` microcode routines):
  - `<19>` (`#x080000`): Scratchpad / Data Bus **Read Strobe** (issued 3 cycles ahead of `ld rd`)
  - `<18>` (`#x040000`): Scratchpad / Data Bus **Write Strobe** (paired with `st` `0x09`)
  - `<17>` (`#x020000`): **Difference Engine** step strobe (`Difference-Engine-Test`)
  - `<16>` (`#x010000`): **DP Address Generator** step/load strobe
  - `<21:20>` (`#x300000`): **Address Generator** advance / Auto-Strip / Auto-Stop control
  - `<23>` (`#x800000`): **ASQ Auxiliary / DP-Addr-Gen / Interboard** bus control
  - `<15:7>` (`#x00FF80`): **Pixel Multiplier & Pixel Pipe** horizontal control
  - `<6>` (`#x000040`): **Draw Data Increment** control
  - `<5:0>` (`#x00003F`): **Drawing Processor (DP)** bus / FIFO push-pop / display-memory command field

#### Photon ASQ Companion ASIC External Register Map (`XL-8136` `extn` + `<10:8>`)
Extracted directly from `READ-*` and `WRITE-*` routines in `PHOTON-MAIN:%Default` (`0x002..`/`0x003..` write `ext = 24..27`, `0x006..`/`0x007..` read `ext = 16..19`, 5-bit register index `((ext & 3) << 3) | ((word >> 8) & 7)`):

| Index | Access | Register Name (`ivasm disasm-asq`) | Functional Unit |
| :---: | :---: | :--- | :--- |
| `0x00` | R/W | `asq:sync-control` | Sync Timing |
| `0x01` | W | `asq:sync-test` | Sync Timing |
| `0x02` | R/W | `asq:sync-timing` | Sync Timing |
| `0x04` | R/W | `asq:blank-timing` | Blank Timing |
| `0x05` / `0x06` / `0x07` | W / R/W / W | `asq:diff-op0`, `asq:diff-acc`, `asq:diff-op1` | Difference Engine |
| `0x08` | R | `asq:ad` | ASQ AD Bus Readback |
| `0x09..0x0C, 0x0E` | W / R/W | `asq:addr-gen-{op0,ctrl,op1,acc,last-edge}` | Address Generator |
| `0x10` / `0x11` | R/W / W | `asq:dp-addr-acc`, `asq:dp-addr-inc` | DP Address Generator |
| `0x12, 0x14..0x17` | R/W / W | `asq:fg-{inc,curr-addr,next-addr,curr-count,next-count}` | Framegrabber Counters |
| `0x18..0x1A, 0x1C` | R/W | `asq:soft-matte-sum` (R), `asq:pix-mult-{in,prod-to-in,prod,prod-fudged}` | Pixel Multiplier / Matte |
| `0x1E` | R/W | `asq:bus-comm` | VME `ASQ-COMMUNICATION` |
| `ext=31` | R | `asq:ila` | Interrupt Load Address |

#### Representative Disassembly (`tools/ivasm/bin/ivasm disasm-asq microload-74.ibin --record 75`)
```asm
; --- RESET @#x5C5D (len 7) ---
  #x5C5D: 06E00000 000000  nop
  #x5C5E: 06400010 000000  ldhi r0, #x0010
  #x5C5F: 0660F800 000000  mhwhi r0, #xF800
  #x5C60: 00204000 000000  mov r0, .ssr
  #x5C61: 065E0000 000000  ldhi r30, #x0000       ; r30 = scratchpad base 0
  #x5C62: 020014BE 000000  br #x7120              ; enter *MAIN-QUEUE* dispatch loop
  #x5C63: 0DDE403D 000000  rts ; adr r30+#x403D

; --- EXECUTE-WAIT @#x1C07 (len 2) ---
  #x1C07: 069FFA1F 000000  addi r31, r31, -1      ; back up *FRAME-POINTER* (r31) to re-poll slot
  #x1C08: 0DDE403D 000000  rts ; adr r30+#x403D

; --- EXECUTE-INDIRECT @#x70FE (len 15) ---
  #x70FE: 06FFFC81 080000  adrai r31, r31+(1)  [b1=#x080000: mem-rd]
  #x70FF: 06DE403D 000000  adr r30+#x403D
  #x7100: 06E00000 000000  nop
  #x7101: DFE00000 000000  ld r31                 ; load new *FRAME-POINTER* target
  #x7102: 09BFFB1F 040000  st ; mov r31, r31  [b1=#x040000: mem-wr]
  #x7103: 06FFFC81 080000  adrai r31, r31+(1)  [b1=#x080000: mem-rd]
  #x7104: 06E00000 000000  nop
  #x7105: 06E00000 000000  nop
  #x7106: DDE00000 000000  ld r29                 ; load next opcode
  #x7107: 001D0000 000000  push r29
  #x7108: 423D525D 000000  bf #x710A <EXECUTE-INDIRECT+#xC> ; ext r29, r29[9,10]
  #x7109: 02FFEB40 000000  br #x5C49 <PC-ERROR>
  #x710A: 0AE00000 000000  bsrstk                 ; dispatch entry-table[opcode] via XL-8136 stack call
  #x710B: 09BFFB1F 040000  st ; mov r31, r31  [b1=#x040000: mem-wr]
  #x710C: 0DDE403D 000000  rts ; adr r30+#x403D
```

---

## 9. C11 Emulation Architecture & Status: Milestones 4a, 4b, and 4c (`vme_framethrower.c`)

All three FrameThrower milestones defined in [`docs/color-graphics-plan.md`](../color-graphics-plan.md) §6 are **implemented and live-verified** in pure ISO C11 in [`emu/src/vme_framethrower.c`](../../emu/src/vme_framethrower.c), supporting both **4-board** (`:FOUR-BOARD`, 4 Photon Rev 2 boards in slots `0..3` = Red/Green/Blue/Alpha, `MAIN-CONTROL.BABY-BACKPLANE = 1`, `4 × 8 MiB = 32 MiB` unified RGBA VRAM, per-board 10-bit RAMDACs, per-board 32 KW scratchpads and 2×32 KW microcode banks, global broadcast at `+0x00700000`) and **1-board** (`:SINGLE-BOARD`, slot `0`, 8 MiB VRAM, 8bpp unfolded / 32bpp folded) configurations, with MODE-0 DP/Fill windows, BIT scanout, a **41-opcode** `*MAIN-QUEUE*` Command-Queue HLE engine (including authentic P3 `INTERBOARD-TEST*` opcodes `4..6` and 11-word `INTERBOARD-MOVE` opcode `14`), and **v2 `VME0` sparse snapshots** supporting both 1-board (8 MiB) and 4-board (32 MiB) state.

**Board-Count Selection & Overrides**:
- **Auto (default)**:
  - Secondary color monitor (`--color framethrower`, default base `0x20000000`): defaults to **4-board (`:FOUR-BOARD`)**, verified live in Genera 8.3 (`:FOUR-BOARD T :PHOTONS 4`, `CHECK-INTERBOARD-BUS` pass, 32-bit RGB).
  - Primary CCU console (`--color framethrower --color-primary`, base `0x00000000`): defaults to **1-board (`:SINGLE-BOARD`)** because Genera 8.3's `framethrower-ccu-console` (`i-sys/console.lisp`) hardcodes `:bits-per-pixel 8` when Color/S-Graphics is loaded, while Genera 8.3's FrameThrower driver (`FT:SPAN-FOR-WIDTH` / `FT:INITIALIZE-FRAMEBUFFER`) explicitly rejects 8bpp on multi-board systems (`Error: Specifying 8 bits per pixel for a multi board system not allowed yet`).
- **Explicit override**: `--color framethrower[:<base>][:1b|:4b]`, `--framethrower-boards <auto|1|4>`, `.scm` `:framethrower-boards`, and Machine Setup UI `FT: Auto (4B/1B)` / `FT: 4 Boards` / `FT: 1 Board` toggle.

### 9.1 Milestone 4a — `framethrower-ccu-console` (1-Bit Primary CCU Console, `[DONE]`)

**Source**: `genera-original/sys.sct/i-sys/console.lisp` (lines `564–720`). **Zero ASQ microcode or command-queue logic required.** Verified on MiSTer `boot0.vhd` with both stock `fep330/rom.dump` and clean-room `prom/build/custom-rom.dump`.

**Boot & Operation Sequence**:
1. **Detection / Address & Auto 1-Board Mode**: Passing `--color-primary` attaches FrameThrower at system `0` VME A32 byte base **`0x00000000`** (`VME_FRAMETHROWER_CCU_BASE`, `AM = 0x09`, `:byte-size 4`, `:shuffle :none`) in **1-board (`:SINGLE-BOARD`)** mode by default so stock `i-sys/console.lisp`'s hardcoded `#o41001000` / `#o41001540` offsets match and Color/S-Graphics 8bpp console upgrade succeeds.
2. **CCU Cold-Boot Plumbing**:
   - **SLB switchpack (`emu/src/console_hw.c`)**: Dynamically returns **`0x17`** (bit `<0>` = 1 CCU attached, bit `<4>` = 1 Sony default) when FrameThrower CCU primary is enabled, vs **`0x06`** for the B&W monitor.
   - **MK48T02 NVRAM (`emu/src/nvram_mk48t02.c` + `emu/src/main.c`)**: Bank 0 FEP options use the rotated-byte checksum (`0xFF` for blank options instead of invalid `0x00`), and auto-populate FrameThrower Sony CCU defaults (`type=2, sys=0, sync_ver=2, sync_num=1`, checksum **`0xED`**) when CCU primary is enabled with blank or non-FrameThrower NVRAM (preserving custom valid FrameThrower options, and restoring B&W defaults when CCU is disabled).
   - **Clean-room Boot PROM (`prom/src/fepfs-boot.lisp`)**: Copies disk label word 55 (`labl-color-startup-dpn`) into `VMA-BOOT-COLOR-STARTUP-DPN` (`0xF8000F37`) with `(unit << 27)` so `I333-kernel.fep` boots directly onto the FrameThrower CCU console.
3. **Mode Setup**: Writes **`0x10B`** (`MODE-ENABLE = 1`, `ADDRESS-MODE = 11` `PLANE`, `FILL/DP-ACCESS = 0`) to `DISPLAY-MEMORY-MODE-0` (`+0x00840200` / `#o41001000`).
4. **RAMDAC Setup**: Programs indirect RAMDAC ports `+0x00840360..0x00840363` (`#o41001540..#o41001543`):
   - Sets `PIXEL-READ-MASK-LOW` (`0x204`) = `0x01`, `PIXEL-READ-MASK-HIGH` (`0x205`) = `0x00` (restricting lookup to plane 0: indices `0` and `1`).
   - Loads Primary Color Palette entries `0` (background) and `1` (foreground) via `RAMDAC-CONTROL-3`.
5. **Framebuffer Rendering**: Host CPU writes 1-bit monochrome pixels directly into Segment 0 (`+0x00000000`, `PLANE` mode, bitplane 0, LSB-first 32-bit words), presented via the RAMDAC 2-entry palette to SDL3.

### 9.2 Milestone 4b — Genera Dual-Head Color System (`remote-drawing-enabled = nil`, `[DONE]`)

**Sources**: `genera-original/sys.sct/color/photon.lisp.~119~` (`:setup-hardware`, `:set-base-addresses`, `update-hardware-color-map`, `with-photon-remote-environment`) and `initialization.ibin` / `screen.ibin` / `photon-operations.ibin`.

**Default Dual-Head Base & 4-Board Topology**: Without `--color-primary`, FrameThrower attaches at system `8` VME A32 byte base **`0x20000000`** (`VME_FRAMETHROWER_DEFAULT_BASE`) in **4-board (`:FOUR-BOARD`)** mode (4 Photon Rev 2 boards in slots `0..3` = R/G/B/A, `MAIN-CONTROL.BABY-BACKPLANE = 1`, 32 MiB unified RGBA VRAM), keeping the 512 MiB window disjoint from `IVPV` (`0xFE000000`), `IVFB` (`0xF8000000`), and Univision (`0x90000000`).

**What `remote-drawing-enabled = nil` DOES and DOES NOT Bypass**:
- **Bypassed**: Every `tv:remote-screen-*` drawing method in `photon.lisp` (`draw-point`, `draw-rectangle`, `draw-triangle`, `draw-line`, `bitblt`, `draw-1-bit-raster`, `draw-glyph`, `draw-string`, `draw-circle`) is guarded by `(with-photon-remote-environment () ...)` → `(when remote-drawing-enabled ...)`. With `remote-drawing-enabled = nil`:
  - Genera's TV/Color window system falls back to **host CPU direct VMEbus rendering** into `tv:buffer` (`LOGICAL-PIXEL` / `8-BIT` on 1-board, `PIXEL` on 4-board), `packed-mode-bases`, `plane` arrays, and `fill-mode-base` (`FILL-EXPAND` / `FILL-MASK` / `FILL-INVERSE` using `PLANE-MASK-0`, `FILL-DATA-A-0`, `FILL-DATA-B-0`, `DP-ALU-0`).
  - `wait-remote-drawing-idle` becomes a no-op, and `:get-vertical-sync-with-timeout` returns `T` immediately.
  - `update-hardware-color-map` (`WRITE-COLOR-MAP`, `WRITE-COLOR-STENCIL`, `WRITE-ALTERNATE-MAP` in `screen.ibin:3099–3260`) writes **directly to `RAMDAC-CONTROL-0..3`**, never touching the ASQ.
- **NOT Bypassed (Runs During `:setup-hardware`)**:
  - `PROBE-FOR-PHOTON-SYSTEM` (`probe.ibin`) probes all 64 system bases × 8 slots via `ID-PROM` (`+0x00840000`), requiring proper VMEbus bus-error responses on empty slots and valid Photon ID PROMs (`PN = 0x00029B69`, `SN = 1200..1203 >= 400` for Rev 2, checkwords `0xAA`/`0x55`/`0x00`/`0xFF`).
  - `INITIALIZE-FRAMEBUFFER` (`initialization.ibin`) runs the full bring-up sequence:
    1. `RESET-HARDWARE` → `INITIALIZE-BOARD` (`REFRESH-PERIOD`, `DISPLAY-MEMORY-CONFIGURATION`, `MAIN-CONTROL.COMPONENT` / `SYSTEM-SIZE`, `SETUP-DPS`, `SETUP-ASQ-FOR-DP-ACCESS` programming `DISPLAY-MEMORY-MODE-0..7`).
    2. `CLEAR-SCRATCHPAD` & `LOAD-FRAMEBUFFER` (runs `INTERPRET-MICROLOAD-RECORDS` writing `MICROCODE-BANK-0/1`, backed by per-board 32 KW×2 RAM arrays).
    3. `INITIALIZE-COMMAND-QUEUE` → `START-UCODE-FROM-0` (sets `MAIN-CONTROL.RUN = 1`, `GLOBAL-ACCESS-ENA = 1`).
    4. `INITIALIZE-SCREEN` → `WRITE-NEW-BIT` (writes 10-word `VIDEO-BLOCK`s into `*BIT-QUEUE*` `0x1000`, inspects `*BIT-FRAME-POINTER*` `0x403F`).
    5. `START-SYNC` → pushes a 2-word **`*SYNC-INTR-INIT` (`3`)** packet to `*MAIN-QUEUE*` (`0x2000`), then calls **`ENSURE-SYNC-VIDEO-CLOCKS`** which **polls `VIDEO-CONFIGURATION` bit `14` (`SOFT-SPARE`) until it becomes `0`**.
    6. Multi-board (`:FOUR-BOARD`) runs `CHECK-INTERBOARD-BUS` (`initialization.ibin:1301`), which executes `TEST-INTERBOARD` (`*INTERBOARD-TEST*` = opcodes `4..6`) across slots `0..3`; single-board (`:SINGLE-BOARD`, 8 MiB VRAM, 8-bit pseudo-color or 32-bit folded) bypasses `CHECK-INTERBOARD-BUS`.

**Executive/Sync & Interboard ASQ HLE in `vme_framethrower.c`**:
- On `MAIN-CONTROL` transition to `RUN = 1` (with `ASQ-RESET = 1`): initializes `scratchpad[0x403D]` (`*FRAME-POINTER*`) = `0x2000` and `scratchpad[0x403F]` (`*BIT-FRAME-POINTER*`) = `0x1000` (if `scratchpad[0x1000]` is non-zero).
- On any VME write to `scratchpad[*FRAME-POINTER*]` (local or global broadcast at `+0x00700000`), `ft_drain_main_queue()` dispatches:
  - `1` (`*EXECUTE-WAIT`): stays parked.
  - `2` (`*EXECUTE-INDIRECT`): sets `*FRAME-POINTER* = scratchpad[FP + 1]`.
  - `3` (`*SYNC-INTR-INIT`): clears `VIDEO-CONFIGURATION.SOFT-SPARE` (`bit 14`), latches active `*BIT-FRAME-POINTER* = 0x1000` when unset, advances `*FRAME-POINTER* += 2`.
  - `4..6` (`*INTERBOARD-TEST*`): authentic P3 interboard bus test transfer across boards (`CHECK-INTERBOARD-BUS` pass), advances `*FRAME-POINTER* += 2`.
  - `7` / `8` (`*WAIT-FOR-VERTICAL-RISING-EDGE` / `*WAIT-FOR-VERTICAL-ON`): stalls until next 60 Hz VBLANK tick (`16.67 ms` period), then advances `*FRAME-POINTER* += 1`.
  - `14` (`*INTERBOARD-MOVE`): authentic 11-word P3 inter-board VRAM move.
- Emulates VRAM address translation across segments `0..6` (`MODE-0` DP registers + `FILL-EXPAND`/`FILL-MASK`/`FILL-INVERSE`, `PLANE`, `8-BIT`, `PIXEL`), per-board `RAMDAC-CONTROL-0..3` (1024-entry primary + 256-entry alternate + 32-entry overlay palettes), and BIT scanout reading `VIDEO-BLOCK` at `*BIT-FRAME-POINTER*` (`0x403F`).

### 9.3 Milestone 4c — Accelerated Drawing: Shipped Command-Queue HLE vs. ASQ LLE (`[DONE]`)

| Criterion | **Command-Queue HLE** (Shipped in `vme_framethrower.c`) | **ASQ LLE** (Emulate 56-bit ASQ Microengine) |
| :--- | :--- | :--- |
| **Primary-Source Documentation** | **100% documented**: all 289 opcode numbers (`command-queue.ibin`) and exact argument layouts (`interface-routines.ibin`) recovered via `tools/ivasm/ unbin`. | **100% decoded (`Weitek XL-8136` + `XL-8137` + Bank 1)**: `153,198 / 153,198` words of `microload-74.ibin` and `418 / 418` words of `i328-framethrower.sync.~1~` disassemble cleanly via `tools/ivasm/bin/ivasm disasm-asq`, though exact sub-cycle DP/Pixel-Pipe/Difference-Engine ASIC timing remains reverse-engineered. |
| **Shipped Scope for Genera UI** | **41 `*MAIN-QUEUE*` opcodes implemented**: `1..8` (exec/sync/P3 `INTERBOARD-TEST*` `4..6`), `9..20` (`DRAW-LINE*`, `DRAW-RECTANGLE`, `DRAW-TRIANGLE`, `BITBLT`, 11-word P3 `INTERBOARD-MOVE` `14`, `BITBLT-CHAR*`, `BITBLT-STIPPLE*`, `DRAW-STRING*`), `251..254` (`DRAW-CIRCLE*`), `255..267` (`ADD-{TRIANGLE,RECTANGLE,LINE,CHAR,STIPPLE,STRING,BITBLT}*`), and `275..278` (`ADD-CIRCLE*`). | Must faithfully execute `rev-1`/`rev-2` `Photon-Main-Microcode`, 62 sync programs, DP state machines, Difference Engine, Address Generator, and Pixel Multiplier with cycle/pipeline fidelity. |
| **Performance** | **Native C speed** (microseconds per BLT/fill/string directly on host VRAM buffer). | Heavy emulation overhead (56-bit horizontal microcode loop per pixel). |
| **Risk & Maintenance** | Low risk; any unimplemented opcode logs cleanly to `*ERROR-FLAG*` (`0x405A`) / `*ERROR-PC*` (`0x405B`) and parks cleanly. | High risk of subtle rendering corruption or hangs in cycle-coupled microcode pipelines. |

**Shipped Architecture**: `emu/src/vme_framethrower.c` implements **Command-Queue HLE** across all three milestones (4a 1-board CCU primary console at `0x00000000` with `--color-primary`, 4b direct color system at `0x20000000` defaulting to 4-board `:FOUR-BOARD` with `remote-drawing-enabled = nil`, and 4c accelerated `*MAIN-QUEUE*` drawing with `remote-drawing-enabled = t`).

---

## 10. Open Items (`TBD`)

Items not explicitly specified in the Genera 8.3 primary sources examined so far:

1. **56-bit ASQ Microinstruction ISA — `[RESOLVED]`**: Confirmed from board photography (`PCBA 170857`) and Weitek XL-Series documentation as **`Weitek XL-8136` (PSU) + `XL-8137` (IPU)** in `MICROCODE-BANK-0` (`<31:0>`) plus a 24-bit Photon ASIC horizontal control word in `MICROCODE-BANK-1` (`<23:0>`), fully disassembled in `tools/ivasm/bin/ivasm disasm-asq` (§8.4). Command-Queue HLE remains the shipped C11 emulator path (`emu/src/vme_framethrower.c`) for native rendering speed.
2. **Optional `PHOTON-FPU:*` Daughterboard Scratchpad Microcode**: `20` FPU records in `microload-74.ibin` target the optional **Weitek `XL-3132` (`WTL 3132`)** socket and are not yet decoded in `ivasm disasm-asq`.
3. **`DEBUG-MEMORY` (`+0x008403A0`) & `DRAW-DATA-CONTROL` / `SHIFT-CONTROL` (`MODE-0` offsets `23, 30, 31`)**: Exact bit-level hardware semantics not exercised by standard Genera screen drivers (`photon.lisp`).
4. **RAMDAC Silicon ID (`0x200`)**: Exact expected readback byte of `Bt462` `RAMDAC-CONTROL.ID-REG` (unused during normal `INITIALIZE-RAMDAC`, only read by diagnostics).

---

## 11. Related Documentation & Primary Sources

- [Volume 4 — Merlin-II Motherboard Core, Timers, Interrupts & VMEbus Architecture](./04-merlin-ii-core-and-vmebus.md) — VIC068 VMEbus master/polled windows and interrupt masks.
- [FrameThrower Architecture & Pipelines](../framethrower-architecture-and-pipelines.md) — Concise architectural guide to Photon's three execution pipelines, `*MAIN-QUEUE*` protocol, and shipped Command-Queue HLE.
- [Color Graphics Plan](../color-graphics-plan.md) — Univision UDC-3400 architecture and Milestones 1–4 roadmap.
- [`tools/ivasm/`](../../tools/ivasm/) — Ivory `.ibin` disassembler/assembler used to inspect and verify all 16 FrameThrower `.ibin` drivers and `ifep/i328-framethrower.sync.~1~`.
- Primary Genera 8.3 sources (local, git-ignored):
  - `genera-original/sys.sct/color/framethrower/{probe,hardware-definitions,basic,photon-hardware,photon-operations,avp-hardware,avp-operations,command-queue,screen,bitmap,initialization,interface-routines,xl-io,xl-ops,xl-ui,video}.ibin*`
  - `genera-original/sys.sct/color/framethrower/microload-74.ibin.~1~`
  - `genera-original/sys.sct/color/framethrower/sync/{cadbuffer,ntsc,pal,hdtv,misc}.lisp*`
  - `genera-original/sys.sct/color/photon.lisp.~119~`
  - `genera-original/sys.sct/i-sys/console.lisp` (`framethrower-ccu-console`)
  - `genera-original/sys.sct/ifep/i328-framethrower.sync.~1~`
