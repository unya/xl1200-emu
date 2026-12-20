# Volume 7 — VMEbus Color Graphics: Univision UDC-3400 & Symbolics FrameThrower (Photon + AVP)

This volume documents the VMEbus color graphics subsystems supported by the **Symbolics XL1200 / XL1201** (Merlin-II) under Genera 8.3 and IFEP:

1. A concise summary of the **Merlin-II VMEbus / VIC068** host bridge and the **Univision UDC-3400 (Intel 82786)** 8-bit color display controller (cross-referencing [Volume 4](./04-merlin-ii-core-and-vmebus.md) and [`docs/plans/color-graphics-plan.md`](../plans/color-graphics-plan.md)).
2. A register-level hardware and protocol specification for the **Symbolics FrameThrower (Photon + AVP)** (internal codename **Iguana**) high-resolution 8-bit / 24-bit / 32-bit color graphics and video subsystem, derived from Genera 8.3 primary sources and Photon hardware documentation:
   - Compiled Genera 8.3 FrameThrower drivers (`genera-original/sys.sct/color/framethrower/*.ibin*`), disassembled and verified via [`tools/ivasm/`](../../tools/ivasm/) (`17/17` lossless round-trip disassembly verification including `ifep/i328-framethrower.sync.~1~`).
   - High-level Genera color screen driver (`genera-original/sys.sct/color/photon.lisp.~119~`).
   - Cold-boot / console FrameThrower driver (`genera-original/sys.sct/i-sys/console.lisp`, `framethrower-ccu-console`).
   - Sync timing sources (`genera-original/sys.sct/color/framethrower/sync/{cadbuffer,ntsc,pal,hdtv,misc}.lisp*`) and IFEP binary sync profile (`genera-original/sys.sct/ifep/i328-framethrower.sync.~1~`).
   - Board-level silicon photography of a Symbolics Photon card (`PCBA 170857`, `S/N 388`, 1990) archived from Peter Paine's Symbolics hardware gallery (`asl.dsl.pipex.com/symbolics/photos/xl/DSC_7954-photon.jpg`), paired with Weitek XL-Series documentation (`XL-Series Overview`, `XL-8136`, `XL-8137`), TI `TMS34082` documentation, and Symbolics' Iguana/Photon programmer's model specifications, which enabled **100% (`153,198 / 153,198` words, `0` unknown)** disassembly of `microload-74.ibin` and `i328-framethrower.sync.~1~` via `tools/ivasm/bin/ivasm disasm-asq`.

Any remaining unexercised diagnostic bitfields or unverified silicon readback bytes are explicitly marked **`TBD`**.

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

> **Cross-Reference**: See [`docs/plans/color-graphics-plan.md`](../plans/color-graphics-plan.md) (§3–§5) for the complete Univision UDC-3400 register map and C11 emulator implementation (`emu/src/vme/vme_univision.c`), and [`docs/framethrower-architecture-and-pipelines.md`](../framethrower-architecture-and-pipelines.md) for a concise architectural overview of FrameThrower's three execution pipelines, lock-free command queues, and HLE/LLE emulation strategy. The remainder of this volume provides the complete register-level specification for the native **Symbolics FrameThrower (Photon + AVP)** hardware.

---

## 2. Symbolics FrameThrower System Architecture

**FrameThrower** (internal Symbolics codename **Iguana**) is Symbolics' native single-slot **9U VMEbus** (`14"×16"`, `PCBA 170857`) color graphics and broadcast video platform for the XL1200/MacIvory product family (Lisp package `FT:` in `genera-original/sys.sct/color/framethrower/defsystem.lisp.~23~`). Its custom silicon comprises three semi-custom VLSI ASIC families (**`PHOTON ASQ`**, **8× `L1A3686 PHOTON DP`**, and **2× `L1A3707` `PHOTON VDP`**) coupled to a Weitek `XL-8136`/`XL-8137` microengine and an optional Texas Instruments **`TMS34082`** 64-bit floating-point graphics processor.

```text
+-----------------------------------------------------------------------------+
|            Merlin-II VMEbus (Slave-Only A32D32 + BLT, AM=0x09..0x0F)        |
+-----+-------------------------+-------------------------+-------------------+
      |                         |                         |
      | Slot 0..7 (P3 center)   | Slot 0..7               | Slot 0..7
+-----v-----------------+ +-----v-----------------+ +-----v-------------------+
|  Photon Board 0 (Red) | | Photon Boards 1..3    | | Optional AVP Board(s)   |
|  PN 0x00029B69        | | (Green, Blue, Alpha)  | | - NTSC/PAL-AVP 0x29B83  |
|  - 8 MB VRAM (4Kx2K)  | | - 8 MB VRAM each      | | - 601-AVP      0x29B9F  |
|  - 8x Drawing Proc.   | | - Synchronized via P3 | | - Universal-AVP 0x29BA5 |
|  - ASQ (12 MHz, 56b)  | |   inner row (Interbd  | |   Video sync & digitizer|
|  - 32 KW Scratchpad   | |   Data Bus, Handshake,| |   (32b DVC -> Photon)   |
|  - 4x 8-bit RAMDACs   | |   Sync, VME Wait)     | +-------------------------+
|  - Opt. TI TMS34082   | +-----------------------+
+-----------------------+
```

### 2.1 Board Topologies & VRAM Capacity

Confirmed from `(FLAVOR:METHOD FRAMEBUFFER-WORD-LENGTH FRAMEBUFFER)` and `FRAMEBUFFER-BYTE-LENGTH` (`basic.ibin`), `INITIALIZE-FRAMEBUFFER` (`initialization.ibin`), and Photon hardware documentation:

| Configuration | Photon Boards | VRAM Address Window | Physical VRAM | Typical Pixel Modes |
| :--- | :---: | :---: | :---: | :--- |
| `:SINGLE-BOARD` | 1 | `0x00200000` words (2 MW) | **8 MB** (`4K×2K×8`) | 8-bit pseudo-color (unfolded) or 32-bit RGBA (`:FOLDED`, `2K×1K×32` on 1 board) |
| `:TWO-BOARD` | 2 | `0x00400000` words (4 MW) | **16 MB** (`4K×2K×16`) | 16-bit / dual-component |
| `:THREE-BOARD` | 3 | `0x00800000` words (8 MW) | **24 MB** (`4K×2K×24`) | 24-bit RGB |
| `:FOUR-BOARD` | 4 | `0x00800000` words (8 MW) | **32 MB** (`4K×2K×32`) | 32-bit RGBA (Red, Green, Blue, Alpha boards) |

**Key architectural concepts**:
- **Clocks**: Production Photon boards run the ASQ, VRAM, and optional FPU at **12 MHz (`83 ns` cycle)** derived from a 24 MHz oscillator (Rev 1 prototypes ran at **10 MHz / `100 ns`**; `12.5 MHz / 80 ns` was the original design target). Video pixel clocks span `11.25–155 MHz` unfolded (`<= 120 MHz` folded) across four VCO divider bands (`/8, /4, /2, /1`).
- **Folded vs. Unfolded**: Each Photon board holds **8 MB of VRAM** (`64 × 256K×4` / `32 × 1M-bit` VDRAMs organized as 8 bitplanes × 256K 32-pixel words = `4K×2K` pixels, with 32 × 512-bit serial shift registers per bitplane = 16K-pixel aggregate shift register). In **unfolded 8-bit mode**, each board supplies one 8-bit component (R, G, B, or A) across a 4-board set, or a single 8-bit indexed screen on a 1-board system. In **folded 32-bit mode** (`VDP-CONTROL-2.FOLDED-MODE = 1`, `DP-ALU-n.FOLDED = 1`), a single Photon board packs four horizontally adjacent 8-bit physical pixels (`R, G, B, A`) into one logical 32-bit pixel (`2K×1K` = 2M logical pixels total).
- **8 Drawing Processors (DPs) per Photon**: Each Photon board carries **8× `L1A3686 PHOTON DP`** ASICs (`DP-CONFIGURATION.DPS-PER-BOARD = 8-DPS`, bit `<8>` = `0x100`), assigned to 8 bitplanes (`BITPLANE = component * 8 + i` for `i = 0..7` in `SETUP-DPS`, `photon-operations.ibin`), paired with **2× `L1A3707` (`P/N 116220`) `PHOTON VDP`** Video Display Processors, **4× Brooktree `Bt461` / `Bt462KG135`** 135 MHz 8-bit RAMDACs (`Bt461` in the architectural spec; `Bt462KG135` on `PCBA 170857`), and a **`Bt438KC`** clock generator. There is **no dedicated hardware cursor generator**; cursors and overlays use VDP overlay modes with the RAMDAC's 32-entry overlay palette or software BITBLT.
- **Address Sequencer (ASQ)**: Combines a **Weitek `XL-8136` Program Sequencing Unit (PSU)**, a **Weitek `XL-8137` 32-bit Integer Processing Unit (IPU)**, and Symbolics' custom **`PHOTON ASQ`** companion ASIC. It executes **56-bit horizontal microinstructions** from a 32K × 56-bit live-accessible SRAM store (`MICROCODE-BANK-0` `<31:0>` + `MICROCODE-BANK-1` `<55:32>`), driving per-scanline video sync interrupts (`EXT1`) and Block Index Table (BIT) scanout while processing asynchronous 2D/3D/compositing commands from the **32K × 32-bit (128 KiB) Scratchpad SRAM** (`*MAIN-QUEUE*`).
- **Optional Floating-Point Unit (`TI TMS34082`)**: An empty 144-pin PGA socket accepts a **Texas Instruments `TMS34082`** 64-bit IEEE-754 floating-point graphics processor running in **host-independent mode**. Rather than sharing the `XL-8136`/`XL-8137` coprocessor instruction bus, the `TMS34082` executes its own 32-bit instructions and accesses data directly out of the shared **32 KW Scratchpad SRAM** starting at word address `0x0000` (with lower bus priority than ASQ and VMEbus). It is controlled via `FPU-CONTROL.FPU-RESET<20>` (`1` = halted, `0` = run from `0x0000`), signals completion on `COINT` (polled by ASQ via `FPCN`, `uCBUS<20:19> = 3` / `cop #xF80000`), and is detected by Genera's `CHECK-FOR-FPU` (`photon-operations.ibin.~19~`) by running a 7-word `TMS34082` test stub in Scratchpad (NOT via `ID-PROM[27]`).
- **Hardware Revisions**: `(FLAVOR:METHOD HARDWARE-VERSION PHOTON)` (`basic.ibin`) returns **`1`** if any Photon board in the framebuffer has `SERIAL-NUMBER < 400` (`0x190`), and **`2`** otherwise. `microload-74.ibin` ships separate `rev-1` and `rev-2` builds of `Photon-Main-Microcode` (version 85) and `Photon-FPU-Microcode`. Key Rev 1 → Rev 2 hardware additions include the 12 MHz production clock (vs 10 MHz prototype), 2nd-generation 1 Mbit VDRAMs supporting split shift-register transfers (`uMISC = 5` DSF), `MAIN-CONTROL<15,17>` (`LOCAL-SYNC-FROM-FRONTPLANE`, `BABY-BACKPLANE-PRESENT`), `VIDEO-CONFIGURATION<15,29>` (`CLEAR-CLOCK-ERROR`, `CLOCK-ERROR`), and widened `VIDEO-BACKTIMING` coarse delay (`<18:9>` vs `<15:8>`).

---

## 3. VMEbus Address Space, Slot Probing & ID PROM Layout

### 3.1 VMEbus Capabilities, Address Formation & Reset Domains (`hardware-definitions.ibin`)

- **Slave-Only A32/D32 + BLT Interface**: Photon is a **VMEbus slave exclusively** (no VMEbus master or DMA capability). It supports **A32** extended addressing and **D32** longword transfers exclusively (no A24/A16, no D16/D8, and no unaligned byte-boundary transfers). It supports **BLT** block transfers plus an on-board read-ahead buffer for pipelined non-BLT reads, and responds to **all 6 A32 Address Modifiers (`AM<5:0>`)**: `0x09` (NP Data), `0x0A` (NP Prog), `0x0B` (NP BLT), `0x0D` (Sup Data), `0x0E` (Sup Prog), and `0x0F` (Sup BLT).
- **VMEbus Read Side Effects**: Reads across the entire Photon aperture have **no side effects except**: (1) **RAMDAC control ports** when `MAIN-CONTROL.RAMDAC-READ-ENA<11> = 1` (auto-incrementing the 10-bit indirect address), and (2) **Debug Memory** (`+0x008403A0`, advancing its 9-read trace pointer). Debugger/snapshot inspection paths therefore require a side-effect-free `.peek` hook.
- **Dynamic Aperture & Slot Decoding**: A 6-bit base DIP switch matches VME `A<31:26>` (word `<29:24>`, aligned on a 16 MW = `64 MiB` boundary, `system-number` ∈ `0..63`). `MAIN-CONTROL.SYSTEM-SIZE<7:5>` masks the low 3 DIP bits to select **16 MW (64 MiB, `000` reset default)**, **32 MW (128 MiB, `001`)**, **64 MW (256 MiB, `011`)**, or **128 MW (512 MiB, `111`)** — all boards in a multi-board system share DIP and `SYSTEM-SIZE`. Each board's **3-bit physical slot (`0..7`)** is strapped via the P3 center-row backplane wiring (defaulting to `0` standalone); private P3 VME "wait" lines coordinate multi-board `DTACK` transparently to software.
- **VMEbus Interrupts (RORA)**: `VMEBUS-INTERRUPT` (`+0x00840100`) implements **RORA (Release on Register Access)** rather than ROAK. Writing a non-zero 3-bit `INTR-LEVEL<7:5>` (`1..7`) asserts the corresponding VME IRQ line; on IACK, Photon returns the full 8-bit **`{INTR-LEVEL<2:0>, INTR-ID<4:0>}`** on `D<7:0>` **without clearing the interrupt**. Software must clear `INTR-LEVEL` to `0` (or assert `SOFT-RESET`) to release the IRQ.
- **Four Jumper-Mapped Reset Domains**: Photon responds to VME `SYSRESET` and on-board Power-up Reset (`ACFAIL` is ignored), partitioned into four jumper-selectable reset domains (default mapping):
  1. **`SOFT-RESET` (`SYSRESET`)**: Clears VMEbus interface state and `VMEBUS-INTERRUPT` only (preserving VRAM refresh across warm host resets).
  2. **`HARD-RESET` (Power-up)**: Clears `MAIN-CONTROL` (**except** `RUN<18>`), clears `INTERBOARD-CONTROL`, and sets `FPU-CONTROL.FPU-RESET<20> = 1`.
  3. **`VIDEO-CONTROL-RESET` (Power-up)**: Clears `VIDEO-CONFIGURATION<23:0>` (asserting active-low `VIDEO-RESET<7> = 0`), resetting VDP registers with `VDP-CONTROL-2.FOLDED-MODE = 1` and `LINE-LENGTH<9:8> = 3`.
  4. **`ASQ-RUN-ENA-RESET` (Power-up)**: Clears `MAIN-CONTROL.RUN<18>` and `FRAMEGRABBER-CONTROL.FRAMEGRAB<20>`.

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
- Notice that octal `#o40000000` = hex `0x00800000` (bit 23 = local device space). Thus `slot 0` local devices start at `+0x00800000` words (`+0x02000000` bytes from system VME byte base), `slot 1` at `+0x00900000` words, ..., `slot 7` at `+0x00F00000` words (each 1 MW slot: low 512 KW Scratchpad + Control Regs, high 512 KW Microcode), and **global broadcast** devices sit at `+0x00700000` words (`+0x01C00000` bytes; low 512 KW Scratchpad + Regs, high 512 KW Microcode).

> **Segment 0 (`128 MW` aperture) Sub-Regions & Unused Gap**:
> - `0x0000000..0x001FFFFF` (2 MW): **Mode 0** — when `FILL/DP-ACCESS = 1`, `0x000000..0x07FFFF` maps DP registers, `0x080000..0x0FFFFF` maps `FILL-EXPAND`, `0x100000..0x17FFFF` maps `FILL-MASK`, and `0x180000..0x1FFFFF` maps `FILL-INVERSE`.
> - `0x00200000..0x006FFFFF` (5 MW): **Unused** (unmapped hole inside Segment 0).
> - `0x00700000..0x007FFFFF` (1 MW): **Global Device Space** (broadcast writes; **byte-lane-sliced reads**).
> - `0x00800000..0x00FFFFFF` (8 MW): **Physical Slots `0..7`** (1 MW local device space per slot).
> - `0x01000000..0x07FFFFFF` (112 MW): **Display Memory Modes `1..7`** (16 MW per segment).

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
| `0x00800000` | `#o40000000` | `0x02000000` | **`SCRATCHPAD-MEMORY`** | R/W | **32K × 32-bit (128 KiB)** shared SRAM: FPU code/data, BIT/Vertical/Main ASQ queues, consumer pointers (§4.9) |
| `0x00840000` | `#o41000000` | `0x02100000` | **`ID-PROM`** | RO | 32-word board identification PROM (§3.3) |
| `0x00840100` | `#o41000400` | `0x02100400` | **`VMEBUS-INTERRUPT`** | R/W | RORA VMEbus interrupt vector ID (`<4:0>`) & IRQ level (`<7:5>`) |
| `0x00840200..207` | `#o41001000..1007` | `0x02100800..81C` | **`DISPLAY-MEMORY-MODE-0..7`** | R/W | Address-translation mode registers for the 8 VRAM segments (`0..7`) *(reads gated by `MEM-RESET<1>=1`)* |
| `0x00840208` | `#o41001010` | `0x02100820` | **`DISPLAY-MEMORY-CONFIGURATION`** | R/W | VRAM column size, bus address size, arbiter priority & test *(reads gated by `MEM-RESET<1>=1`)* |
| `0x0084020A` | `#o41001012` | `0x02100828` | **`REFRESH-PERIOD`** | R/W | 9-bit two's-complement DRAM refresh reload (`<8:0>`, counts up to `511`; default `371` = `0x173`) |
| `0x0084020B` | `#o41001013` | `0x0210082C` | **`REFRESH-COUNT`** | RO | Current 9-bit refresh up-counter (`<8:0>`) |
| `0x0084020C` | `#o41001014` | `0x02100830` | **`ASQ-COMMUNICATION`** | R/W | `<3:0>` `ASQ-STATUS` (VME RO, ASQ R/W); `<7:4>` `BUS-STATUS` (**VME R/W**, ASQ RO) |
| `0x0084020F` | `#o41001017` | `0x0210083C` | **`ASQ-REVISION`** | RO | ASQ ASIC revision byte (`<7:0>`, `0` on Rev 1) |
| `0x00840300` | `#o41001400` | `0x02100C00` | **`MAIN-CONTROL`** | R/W | Master control: DP enable, resets, component ID, system size, ASQ run/step/EXT4 IRQ, global access |
| `0x00840320` | `#o41001440` | `0x02100C80` | **`FRAMEGRABBER-CONTROL`** | R/W | Framegrabber trigger/SOF status (`DVC CTL1/CTL0`) & grab enable |
| `0x00840340` | `#o41001500` | `0x02100D00` | **`INTERBOARD-CONTROL`** | R/W | Multi-board P3 interboard bus routing & 4 interleaved wire-ORed handshake pairs |
| `0x00840360..363` | `#o41001540..1543` | `0x02100D80..D8C` | **`RAMDAC-CONTROL-0..3`** | R/W | Indirect 4×8-bit RGBA RAMDAC address, control, alternate & primary palette ports (§4.5) |
| `0x00840368` | `#o41001550` | `0x02100DA0` | **`PAN`** | R/W | VDP horizontal fine pan (`<4:0>`, folded uses `<4:2>`, pan before zoom) |
| `0x00840369` | `#o41001551` | `0x02100DA4` | **`ZOOM`** | R/W | VDP horizontal zoom factor − 1 (`<7:0>`, `1..256×`) |
| `0x0084036A` | `#o41001552` | `0x02100DA8` | **`VDP-CONTROL-2`** | R/W | Color map segment, overlay mode, alternate map, stencil & folded-mode (`<7>`, resets to `1`) |
| `0x0084036B` | `#o41001553` | `0x02100DAC` | **`VDP-CONTROL-3`** | R/W | Overlay RGB replacement enables, zero-count status, update timing (self-clearing `<7:6>`) |
| `0x0084036C..36D` | `#o41001554..1555` | `0x02100DB0..DB4` | **`LINE-START-0` / `LINE-START-1`** | R/W | VDP 10-bit active line start (`<9:0>`) + `LINE-START-1<7>` `CTL-RD-LINE-COUNT` test mux |
| `0x0084036E..36F` | `#o41001556..1557` | `0x02100DB8..DBC` | **`LINE-LENGTH-0` / `LINE-LENGTH-1`** | R/W | VDP 10-bit active line length (`<9:0>`, `+2` groups, `<9:8>` resets to `3`; reads `LINE-COUNT<10:0>` if test mux set) |
| `0x00840370` | `#o41001560` | `0x02100DC0` | **`VIDEO-BACKTIMING`** | WO | Fine (`<7:0>`, ~1.5 ns) and coarse (`<15:8>` Rev 1 / `<18:9>` Rev 2, 4-pxclk steps) backtiming delay |
| `0x00840380` | `#o41001600` | `0x02100E00` | **`VIDEO-CONFIGURATION`** | R/W | Genlock, pixel clock divisor, 16 MHz HSYNC divider, EEPOT bit-bang, sync/field/vertical/clock-error status |
| `0x008403A0` | `#o41001640` | `0x02100E80` | **`DEBUG-MEMORY`** | R/W | Optional 8K-deep ASQ trace FIFO (9 sequential reads/entry on `<31:29>` when halted; write clears) |
| `0x008403C0` | `#o41001700` | `0x02100F00` | **`FPU-CONTROL`** | R/W | Optional TI `TMS34082` FPU control (`<20>` `FPU-RESET`: `1`=reset/halt, `0`=run from Scratchpad `0x0000`) |
| `0x00880000` | `#o42000000` | `0x02200000` | **`MICROCODE-BANK-0`** | R/W | ASQ microcode SRAM low 32 bits (`32 KW`, `<31:0>`, live VME R/W stalls ASQ 2 cyc) |
| `0x008C0000` | `#o43000000` | `0x02300000` | **`MICROCODE-BANK-1`** | R/W | ASQ microcode SRAM high 24 bits (`32 KW`, `<23:0>` = `<55:32>`, live VME R/W stalls ASQ 2 cyc) |

> **Local Bus Arbitration & Global Broadcast vs. Byte-Lane-Sliced Reads**:
> - The board's local device bus is time-multiplexed between the ASQ (higher priority) and the VMEbus; both preempt FPU (`TMS34082`) Scratchpad accesses (causing FPU wait states).
> - **Global Writes (`+0x007xxxxx`)**: Fan out the same 32-bit word to every Photon board with `MAIN-CONTROL.GLOBAL-ACCESS-ENA<12> = 1` (used by `ENABLE-GLOBAL-ACCESS` during `INITIALIZE-COMMAND-QUEUE` so `*MAIN-QUEUE*` writes feed all 1–4 boards in parallel).
> - **Global Reads (`+0x007xxxxx`) are Byte-Lane-Sliced**: Every board with **both** `GLOBAL-ACCESS-ENA<12> = 1` and `GLOBAL-READ-ENA<13> = 1` drives **only one byte** of VME `D<31:0>` selected by `MAIN-CONTROL.COMPONENT<4:3>` (`0 → <7:0>`, `1 → <15:8>`, `2 → <23:16>`, `3 → <31:24>`), identical to pixel-mode display reads. (Contrast with `MODE-0` full-copy DP register reads, which are driven onto VMEbus by the board with `COMPONENT == 0`, §4.6.)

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

- `REFRESH-PERIOD<8:0>` (R/W): **9-bit two's-complement** DRAM refresh reload counting **up** to `511` (`0x1FF`; initialized to **`371`** = `0x173` by `INITIALIZE-BOARD`, i.e., `512 - 371 = 141` clocks).
- `REFRESH-COUNT<8:0>` (RO): Current 9-bit refresh up-counter (resettable by ASQ AD-bus write to `#o137`).
- `ASQ-COMMUNICATION`: Contention-free host↔ASQ mailbox — `<3:0>` = `ASQ-STATUS` (VME RO, ASQ R/W via AD Bus `#o036`/`#o136`); **`<7:4>` = `BUS-STATUS` (VME R/W, ASQ RO)**!
- `ASQ-REVISION<7:0>` (RO): Hardware revision of ASQ silicon (`0` on Rev 1). *(Note: reads of `+0x00840200..+0x0084020F` and ASQ AD-bus registers are gated/disabled while `MAIN-CONTROL.MEM-RESET<1> = 0`.)*
- `VMEBUS-INTERRUPT`: **RORA** VMEbus interrupter (cleared by `SOFT-RESET` or writing `LEVEL = 0`, NOT by IACK) — `<4:0>` = `ID` (5-bit vector ID), `<7:5>` = `LEVEL` (3-bit VMEbus IRQ level `1..7`; non-zero asserts IRQ). IACK returns `{LEVEL<2:0>, ID<4:0>}` on `D<7:0>`.

### 4.3 `MAIN-CONTROL`, `FRAMEGRABBER-CONTROL`, `INTERBOARD-CONTROL`, `DEBUG-MEMORY`, `FPU-CONTROL`

#### `MAIN-CONTROL` (`+0x00840300`)

| Bits | Field Name | Access | Polarity / Values |
| :---: | :--- | :---: | :--- |
| `<0>` | `DP-ENABLE` (`MEM/DP OUTPUT ENA`) | R/W | `1` = enable DP & VME display/DP read drivers; `0` = disables output drivers and unlocks `DP-CONFIGURATION` writes (`SETUP-DPS`) |
| `<1>` | `MEM-RESET` | R/W | **Active-low** (`0` = hold display memory, refresh, and Sync Engine [`RESET-SYNC=1`] in reset, and disable reads of `+0x00840200..+0x0084020F` & AD-bus regs; `1` = normal operation) |
| `<4:3>` | `COMPONENT` | R/W | Color component assigned to this Photon: `0` = `RED`, `1` = `GREEN`, `2` = `BLUE`, `3` = `ALPHA` (also selects byte lane on Global Reads and `COMPONENT==0` owner for MODE-0 full-copy DP reads) |
| `<7:5>` | `SYSTEM-SIZE` | R/W | VME address decode window size (masks low 3 DIP bits): `0` = `16MW` (reset default), `1` = `32MW`, `3` = `64MW`, `7` = `128MW` |
| `<8>` | `ASQ-RESET` | R/W | **Active-low** (`0` = forces ASQ uPC to `0` & internal reset; **does NOT halt ASQ** — overrides `uNO-PREEMPT`; `1` = release reset) |
| `<9>` | `SINGLE-STEP` | R/W | `1` = executes 1 microinstruction when `RUN` is written `1`, then **auto-clears `RUN`** (unless overridden by `uNO-PREEMPT`) |
| `<11>` | `RAMDAC-READ-ENA` | R/W | `1` = enable VME readback from `RAMDAC-CONTROL-2/3` (`0` restricts RAMDAC reads to ASQ only) |
| `<12>` | `GLOBAL-ACCESS-ENA` | R/W | `1` = accept writes (and participate in reads when `<13>=1`) on Global space (`0x007xxxxx`) |
| `<13>` | `GLOBAL-READ-ENA` | R/W | `1` = drive `COMPONENT<4:3>` byte lane on Global space reads (requires `<12>=1`) |
| `<14>` | `DVC-OUT` (`DVC-ID-OUT`) | R/W | Enable / drive Digital Video Channel ID/output |
| `<15>` | `LOCAL-SYNC-FROM-FRONTPLANE` | R/W | **Active-low** (`0` = accept local sync from frontplane; Rev 2 addition, unused in Rev 1 spec) |
| `<16>` | `DVC-IN` (`DVC-ID-IN`) | RO | Digital Video Channel input status |
| `<17>` | `BABY-BACKPLANE-PRESENT` | RO | `1` = multi-board baby backplane detected (Rev 2 addition, unused in Rev 1 spec) |
| `<18>` | `RUN` (`ASQ-RUN-ENA`) | R/W | `1` = run ASQ microcode, `0` = halt ASQ (cleared by `ASQ-RUN-ENA-RESET`, **overridden by `uNO-PREEMPT`**) |
| `<19>` | `INTERRUPT` (`ASQ-INTERRUPT`) | R/W | **Level-triggered `EXT4` interrupt from host to ASQ**; stays asserted until cleared by ASQ `uMISC = 4` (Bus Interrupt Acknowledge) |
| `<20>` | `INTERBOARD-FIFO-FULL` | RO | **Active-low** (`0` = interboard RX FIFO full, stalling interboard bus) |

> **ASQ Start/Stop Sequence (`STOP` / `START` / `STOP-AND-START` = `START-UCODE-FROM-0`, `photon-operations.ibin`)**:
> - `STOP`: clears `MAIN-CONTROL.RUN = 0`.
> - `START`: sets `MAIN-CONTROL.RUN = 1`.
> - `STOP-AND-START` (`START-UCODE-FROM-0`): clears `RUN = 0`, pulses `ASQ-RESET = 0` (asserted), then releases `ASQ-RESET = 1` and sets `RUN = 1` so the ASQ starts fetching microcode from PC `0` (`*RESET`).

#### `FRAMEGRABBER-CONTROL` (`+0x00840320`), `INTERBOARD-CONTROL` (`+0x00840340`), `DEBUG-MEMORY` (`+0x008403A0`), `FPU-CONTROL` (`+0x008403C0`)

- **`FRAMEGRABBER-CONTROL` (`+0x00840320`)**: `<18>` = `TRIGGER` (RO, `DVC CTL1`), `<19>` = `START-OF-FRAME` (`FRAME-RESET` RO, `DVC CTL0`), `<20>` = `FRAMEGRAB` (`FRAMEGRAB-ENA` R/W; cleared by `ASQ-RUN-ENA-RESET`; must be `0` when idle to prevent spurious VRAM writes).
- **`INTERBOARD-CONTROL` (`+0x00840340`)**:
  - `<18:16>` = `WRITE-ADDRESS` (3-bit destination slot `0..7`), `<19>` = `BROADCAST` (`010` octal in `<19:16>` = all boards except sender).
  - `<20>` = `ASQ-INTERBOARD-ENABLE` (`0` clears pending TX writes, resets RX FIFO, and disables stalls).
  - `<28:21>` = **4 interleaved open-collector wired-OR handshake pairs** (confirmed identically in `photon-hardware.ibin.~15~` and Photon local-device spec): `<21>` `HANDSHAKE-0-OUT`, `<22>` `HANDSHAKE-0-IN` (RO), `<23>` `HANDSHAKE-1-OUT`, `<24>` `HANDSHAKE-1-IN` (RO), `<25>` `HANDSHAKE-2-OUT`, `<26>` `HANDSHAKE-2-IN` (RO), `<27>` `HANDSHAKE-3-OUT`, `<28>` `HANDSHAKE-3-IN` (RO).
- **`DEBUG-MEMORY` (`+0x008403A0`)**: Optional **8K-deep ASQ trace FIFO** for microcode debugging. Any write clears all `VALID` bits and resets the read pointer. Reads are valid only when ASQ is halted (`RUN = 0`), consuming **9 sequential reads per trace entry** on bits **`<31:29>`** (entry 1 is garbage, entry 2 is the most recent fetch, entry 3 is the previous/executed instruction):
  - Read 1: unused; Read 2: `{VALID, uADDR<31>/INTR-LVL, STALLED_N}`; Read 3: `{ABORTED_N, ABORT_N, NEUT_N (prev entry)}`; Read 4: `{STALL, sp2, sp3}`; Reads 5–9: `uADDR<14:0>` (3 bits per read, MSB-first).
- **`FPU-CONTROL` (`+0x008403C0`)**: `<20>` = `FPU-RESET` (`1` = reset/halt TI `TMS34082`, set by `HARD-RESET`; `0` = run FPU from Scratchpad address `0x0000`).

### 4.4 Video Display Processor (VDP) & `VIDEO-CONFIGURATION` Registers

#### VDP Timing & Overlay Registers (`+0x00840368..0x00840370`)

All VDP control registers (`+0x00840368..+0x0084036F`) use bits `<7:0>` only and are reset when `VIDEO-CONFIGURATION.RESET-VIDEO<7> = 0`:

| Word Offset | Register | Bitfields & Reset Defaults |
| :---: | :--- | :--- |
| `+0x00840368` | **`PAN`** | `<4:0>` `X` (5-bit horizontal fine pixel pan; folded mode uses `<4:2>` with `<1:0>=0`; pan applied before zoom) |
| `+0x00840369` | **`ZOOM`** | `<7:0>` `X` (8-bit horizontal zoom − 1; `0` = 1×, up to `256×`) |
| `+0x0084036A` | **`VDP-CONTROL-2`** | `<1:0>` `COLOR-MAP` (`0..3` segment of 1024-entry palette), `<3:2>` `OVERLAY` (`0` = `NIL`, `1` = `ALPHA-7-6`, `2` = `ALPHA-5-4`, `3` = `COMPARE`), `<4>` `ALTERNATE-REPLACEMENT`, `<5>` `ALTERNATE-MAP`, `<6>` `STENCIL-VISIBILITY-MODE`, `<7>` `FOLDED-MODE` (`1` = 32-bit folded on 1 board, `0` = unfolded; **resets to `1`**) |
| `+0x0084036B` | **`VDP-CONTROL-3`** | `<0>` `OVERLAY-RED`, `<1>` `OVERLAY-GREEN`, `<2>` `OVERLAY-BLUE`, `<3>` `REPLACE-WHEN` (`0` = `ZERO`, `1` = `NONZERO`), `<4>` `ZERO-COUNT` (`CTL-RD-ZERO-COUNT`, RO), `<5>` `UPDATE-ON-BLANK`, `<6>` `UPDATE-ON-VSYNC` (self-clearing), `<7>` `UPDATE-NOW` (self-clearing) |
| `+0x0084036C..36D` | **`LINE-START-0` / `LINE-START-1`** | **10-bit** `LINE-START<9:0>` (`-0<7:0>` low, `-1<1:0>` high; in 4-px folded / 16-px unfolded groups) + `LINE-START-1<7>` = `CTL-RD-LINE-COUNT` test readback mux |
| `+0x0084036E..36F` | **`LINE-LENGTH-0` / `LINE-LENGTH-1`** | **10-bit** `LINE-LENGTH<9:0>` (`-0<7:0>` low, `-1<1:0>` high; `+2` visible groups = `(width >> 2) - 2` folded / `(width >> 4) - 2` unfolded; **`<9:8>` resets to `3`**; reads `LINE-COUNT<10:0>` when `LINE-START-1<7>=1`) |
| `+0x00840370` | **`VIDEO-BACKTIMING`** | **Write-only**: `<7:0>` `FINE` (~1.5 ns steps), `COARSE` (4-pixel-clock steps, up to 1020 pixel clocks total; `<15:8>` in Rev 1 spec vs `<18:9>` in Rev 2 `photon-hardware.ibin`) |

#### `VIDEO-CONFIGURATION` (`+0x00840380`)

| Bits | Field Name | Access | Values / Behavior |
| :---: | :--- | :---: | :--- |
| `<0>` | `GENLOCK` | R/W | `1` = genlock PLL to external/backplane sync separator; `0` = free-run HSYNC divider |
| `<1>` | `SYNC-SOURCE` | R/W | `0` = external sync stripper, `1` = backplane composite sync |
| `<2>` | `BACKPLANE-SYNC-OUTPUT-ENABLE` | R/W | `1` = drive ASQ composite sync onto bidirectional `BACKPLANE SYNC` (set only on `*SYNC-MASTER-BOARD*`, default `:RED`) |
| `<5:3>` | `FREE-RUN-HSYNC-CLOCK` (`<3>`), `-LATCH` (`<4>`), `-DATA` (`<5>`) | R/W | Serial bit-bang for 15-bit programmable divider (`N = 1..32767`, MSB=1) dividing **16 MHz VMEbus `SYSCLK`** (`SET-FREE-RUN-HSYNC`) |
| `<6>` | `XSYNC` | R/W | External sync select |
| `<7>` | `RESET-VIDEO` | R/W | **Active-low** (`0` = reset video clocks/PLL and VDP regs; must pulse `0→1` after changing `PIXEL-CLOCK-DIVISOR`; `1` = run) |
| `<9:8>` | `PIXEL-CLOCK-DIVISOR` | R/W | VCO (`90–160 MHz`) divider: `0` = `/8` (`11.25–20 MHz`), `1` = `/4` (`22.5–40 MHz`), `2` = `/2` (`45–80 MHz`), `3` = `/1` (`90–155 MHz`) |
| `<10>` | `FOLDED-DVC` | R/W | **Active-low** (`0` = folded DVC bus; valid only for `PIXEL-CLOCK-DIVISOR` `0` or `1`) |
| `<11>` | `VDP-TEST` | R/W | VDP test mode enable |
| `<13:12>` | `DVC-OUT-CONTROL` | R/W | DVC output source select |
| `<14>` | **`SOFT-SPARE`** | R/W | **Critical clock-sync handshake flag!** (`<15:14>` are R/W software-interlock scratch bits in Rev 1.) `ENABLE-FRAME-RESET-OUTPUT` sets bit `14` = `1`; `ENSURE-SYNC-VIDEO-CLOCKS` (`photon-operations.ibin:155–169`) spins polling `VIDEO-CONFIGURATION & 0x4000` until the sync microcode clears bit `14` back to **`0`**! |
| `<15>` | `CLEAR-CLOCK-ERROR` | R/W | Rev 2: write `1` then `0` to clear latched `CLOCK-ERROR` (`CLEAR-VIDEO-CLOCK-ERROR`); Rev 1 software scratch bit |
| `<23:16>` | `EEPOT` controls | R/W | 6×100-step digital potentiometer controls (`2H-ELIM`: `0.47–47 µs` in `0.47 µs` steps; `HPULSE`: `0.15–15 µs` in `0.15 µs` steps; `STEP-EEPOT`) |
| `<24>` | `EVEN-FIELD` / `ODD-FIELD` | RO | Interlaced field indicator from sync separator |
| `<25>` | **`VERTICAL`** | RO | Vertical blanking / retrace active status from sync separator |
| `<26>` | `FRAME-RESET` | RO | Frame reset pulse status |
| `<27>` | `SYNC-PRESENT` | RO | External/backplane sync signal detected |
| `<28>` | `BACKPLANE-XSYNC` | RO | Backplane external sync status |
| `<29>` | **`CLOCK-ERROR`** | RO | Rev 2 video PLL clock error flag (`SYNC-VIDEO-CLOCKS` loops resetting video until `CLOCK-ERROR == 0`; unused in Rev 1 spec) |

### 4.5 Indirect RAMDAC Protocol (`RAMDAC-CONTROL-0..3` at `+0x00840360..0x00840363`)

Each Photon board houses **4 parallel 8-bit RAMDACs** — `Bt461` in the architectural specification, shipped on Photon `PCBA 170857` silicon as **4× Brooktree `Bt462KG135`** 135 MHz 10-bit-indexed RAMDACs packed in a single 32-bit VME word (**bits `<7:0>` = Red, `<15:8>` = Green, `<23:16>` = Blue, `<31:24>` = Alpha/Stencil**; in multi-board RGB systems each component board drives its Red RAMDAC output). Confirmed verbatim from `photon-operations.ibin`, `screen.ibin` (`WRITE-COLOR-MAP`, `WRITE-COLOR-STENCIL`, `WRITE-ALTERNATE-MAP`), and `i-sys/console.lisp:593–625`:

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
| `0x200` | `0` | `ID-REG` | RO (**`0x4D`** per 1989 Brooktree Databook p. 5-144 for `Bt461` 170 MHz speed grade; unused during normal init) | — |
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

When `DISPLAY-MEMORY-MODE-0.FILL/DP-ACCESS = 1` (`bit 5`), segment 0 (`MAKE-MODE-ADDRESS base 0 offset`, `0x000000..0x1FFFFF`) exposes all 32 DP control registers (`0..31` dec = `00..37` oct) and three hardware Fill-Mode VRAM write windows (`photon-hardware.ibin`, `photon.lisp:587–601`, Iguana DP spec):

- **DP Process Ownership**: **Processes `0` and `1`** are exclusively for **VMEbus** accesses (`DISPLAY-MEMORY-MODE-n<4>`); **Processes `2` and `3`** are exclusively for the **ASQ processor and Framegrabber** (ASQ memory address bit `<27>`).
- **Register Replication & VME Read Routing**:
  - *Distributed 1-bit/DP (unfolded) or 4-bit/DP (folded)*: `PLANE-MASK-0..3`, `FILL-DATA-A-0..3`, `FILL-DATA-B-0..3`. Every DP drives its own 1 or 4 bus bits; high bits are undefined when fewer than 4 boards are installed.
  - *Full-copy per DP*: `DP-ALU-0..3`, `DP-CONFIGURATION`, `DRAW-DATA-CONTROL`, `SOURCE-SHIFT-CONTROL`, `MASK-SHIFT-CONTROL`. Reads are driven onto the board's internal bus by the single DP per board with `DP-CONFIGURATION.REGISTER-READ-ENABLE<5> = 1`, and onto the **VMEbus** by the board with **`MAIN-CONTROL.COMPONENT<4:3> == 0`**. When an ASQ writes a DP register, it writes **only to the DPs on its own board**, so multi-board full-copy registers can diverge.
  - *Component-scoped 16-bit per DP*: Each DP contains one 16-bit `DRAW-DATA` register and one 16-bit `DRAW-DATA-INCREMENT` register; only DPs whose assigned `BITPLANE` matches the addressed 8-bit (`0..3`) or 16-bit (`0/1`, `2/3`) component respond.

| Segment-0 Word Offset (Dec / Oct) | Name | Bitfields / Purpose |
| :---: | :--- | :--- |
| `0, 4, 8, 12` (`00, 04, 10, 14`) | **`PLANE-MASK-0..3`** | 32-bit per-bitplane write mask for DP process `0..3` (`1` = writable, `0` = write-protected; 4 bits/DP in folded mode; initialized to `-1` by `SETUP-DPS`) |
| `1, 5, 9, 13` (`01, 05, 11, 15`) | **`DP-ALU-0..3`** | `<7:0>` `ALU-FUNC` (3-arg boolean truth table, `#o125` = `0x55` `TV:ALU-SETA` mandatory for proc 0/1); `<9:8>` `SOURCE-DATA-SELECT` (`0`=Bus, `1`=Framegrab, `2`=DrawData×32, `3`=SrcFIFO); `<10>` `BUS-DATA-FROM-FILL-B` (overrides BusData when `SRC-SEL==0`); `<11>` `MASK-DATA-SELECT` (`0`=ExternalMaskPin×32, `1`=MaskFIFO); `<12>` `DEST-DATA-SELECT` (`0`=prev mem-read reg, `1`=DestFIFO); `<13>` `FOLDED-CONFIG`. *(Bits `<12:8>` hardwired `0` for VME processes `0..1`.)* |
| `2, 6, 10, 14` (`02, 06, 12, 16`) | **`FILL-DATA-A-0..3`** | Foreground 32-bit fill color for process `0..3` (`fill-data-1-loc` in `photon.lisp:592`) |
| `3, 7, 11, 15` (`03, 07, 13, 17`) | **`FILL-DATA-B-0..3`** | Background 32-bit fill color for process `0..3` (`fill-data-0-loc` in `photon.lisp:595`) |
| `16..19` (`20..23`) | **`DRAW-DATA-INC-8B-COMP-0..3`** | `<7:0>` 8-bit Draw Data Increment for Components `0..3` (Planes `0-7`, `8-15`, `16-23`, `24-31`) |
| `20..21` (`24..25`) | **`DRAW-DATA-INC-16B-COMP-01/23`** | `<15:0>` 16-bit Draw Data Increment for Components `0/1` (`0-15`) & `2/3` (`16-31`) |
| `22` (`26`) | **`DP-CONFIGURATION`** | `<4:0>` `BITPLANE<4:0>` (`component * 8 + i`), `<5>` `REGISTER-READ-ENABLE` (exactly 1 DP/board), `<10:6>` `DPS-PER-BOARD` (5-bit one-hot: `2-DPS=1`, `4-DPS=2`, **`8-DPS=4` → `0x100`**, `16-DPS=8`, `32-DPS=16`), `<12:11>` `DP-REVISION` (RO, `0` initial), `<31:24>` `WRITE-ENABLES<7:0>` (`bit 24`=DP0..`bit 31`=DP7; active **only** when `MAIN-CONTROL<0> == 0`; undefined on read; verified identically in `photon-hardware.ibin.~15~`) |
| `23` (`27`) | **`DRAW-DATA-CONTROL`** | `<0>` `RAM/FIFO-MODE` (`0`=FIFO auto-inc on POP, `1`=RAM addressed by 8-bit ASQ DP addr), `<1>` `DRAW-DATA-INC-ENA` (enables `DrawData += DrawDataInc + DiffEngSign<15>` on `uDIFF-ENG`), `<2>` `16-BIT-DRAW-ENA` (`0`=8-bit via `BITPLANE<2:0>`, `1`=16-bit / Z-buffer via `BITPLANE<3:0>`) |
| `24..27` (`30..33`) | **`DRAW-DATA-8B-COMP-0..3`** | `<7:0>` 8-bit Draw Data for Components `0..3` (Planes `0-7`, `8-15`, `16-23`, `24-31`) |
| `28..29` (`34..35`) | **`DRAW-DATA-16B-COMP-01/23`** | `<15:0>` 16-bit Draw Data for Components `0/1` (`0-15`) & `2/3` (`16-31`) |
| `30` (`36`) | **`SOURCE-SHIFT-CONTROL`** | `<5:0>` 6-bit rotate-left amount for 64→32 wraparound barrel shifter (`rot64` of `(current << 32) \| registered`, output bits `<63:32>`); `<6>` `IGNORE-FIRST-SOURCE-PUSH` (inits write ptr to `7` so first PUSH clocks saved-word reg without pushing FIFO) |
| `31` (`37`) | **`MASK-SHIFT-CONTROL`** | `<5:0>` 6-bit mask barrel-shifter rotate amount; `<6>` `IGNORE-FIRST-MASK-PUSH` (inits mask write ptr to `7`) |
| `0x00080000` | **`FILL-EXPAND`** | 1-bit-to-pixel write window (`mode 13`): `1` bit writes `FILL-DATA-A`, `0` bit writes `FILL-DATA-B` (masked by `PLANE-MASK`); **reads always return `0x00000000`** |
| `0x00100000` | **`FILL-MASK`** | 1-bit masked write window (`mode 14`): `1` bit writes `FILL-DATA-A`, `0` bit leaves VRAM unmodified via RAS write-mask; **reads always return `0x00000000`** |
| `0x00180000` | **`FILL-INVERSE`** | 1-bit inverted-mask write window (`mode 15`): **`0` bit writes `FILL-DATA-A`**, `1` bit leaves VRAM unmodified via RAS write-mask; **reads always return `0xFFFFFFFF`** |

> **Critical DP Hardware Constraints**:
> 1. **NO VMEbus-Initiated Read-Modify-Write (RMW)**: Although the DP ASIC contains a 3-operand Boolean ALU, **Photon board hardware does NOT support VMEbus-initiated RMW**. VMEbus display and fill writes apply **Plane Mask** and **Fill write-enable masks** only (loaded into the VDRAM write-mask register on the falling edge of `RAS`); `DP-ALU-0/1<7:0>` must always be set to `#o125` (`0x55`, `TV:ALU-SETA`). True boolean RMW (`XOR`, `IOR`, etc.) is performed exclusively by ASQ-initiated operations (`DP Processes 2..3`).
> 2. **3-Operand ALU Formula**: For ASQ operations (`S` = source, `D` = dest, `M` = mask), each bitplane evaluates `(ldb (byte 1 (logand 7 (lognot (+ (* 4 M) (* 2 D) S)))) ALU-FUNC)` — matching `interface-routines.ibin`'s `3-ARG-ALU (alu2) = (dpb alu2 (byte 4 4) alu2)` (`<3:0>` for `M=1`, `<7:4>` for `M=0`, `TV:ALU-SETA = 5 → 0x55`) and `FOLDED-3-ARG-ALU = (dpb 1 (byte 1 13) (3-arg-alu alu2))` (`0x2055`).
> 3. **Folded-Mode Fill & Logical Plane Masks (1-Board 32bpp)**: When `DP-ALU.FOLDED-CONFIG<13> = 1`, each DP uses **4 bits** of `Plane Mask` and `Fill Data A/B` (stride-4 across physical pixels `0,4,8..`, `1,5,9..`, `2,6,10..`, `3,7,11..`). During folded fill-mode writes, **only ONE 8-bit byte** of the 32-bit bus word is consumed per cycle, selected by **`addr<1:0>`**, with each bit replicated 4× (writing **8 logical 32-bit pixels = 32 physical bytes** per cycle; software writes the same 32-bit word to 4 consecutive addresses to fill 32 logical pixels).
> 4. **Draw Data Interpolation**: Each DP updates its 16-bit `DRAW-DATA` register (`DrawData <= DrawData + DrawDataInc + DiffEngSign<15>`) when `uDIFF-ENG` AND `DRAW-DATA-CONTROL.DRAW-DATA-INC-ENA<1>` are asserted; a 16-to-1 mux selects 1 output bit via `{BITPLANE<3> & 16-BIT-DRAW-ENA, BITPLANE<2:0>}`.
> 5. **3× 32×8 RAM/FIFOs**: Each DP holds Source, Mask, and Destination 32-bit × 8-word register files. Source and Mask reads pass through the 64→32 funnel shifter (with independent 32-bit saved-word registers); Destination reads bypass the barrel shifter.

### 4.7 VRAM Addressing Modes (`basic.ibin`, `photon.lisp`, Display Memory Spec)

From `(FLAVOR:METHOD GET-MODE-ADDRESS FRAMEBUFFER)` and `GET-FRAMEBUFFER-ARRAY` (`basic.ibin:663–921`), `MAKE-VME-ARRAY` (`xl-io.ibin:521–563`), `photon.lisp:773–826`, and Photon's Display Memory Addressing specification (`Bus Addr <25:2>` = 24-bit segment word `<23:0>`):

| Mode Symbol | `ADDRESS-MODE` | Valid `plane-select` | Offset Within Segment (`word`) | Element Size (`MAKE-VME-ARRAY`) | Addressing Notes |
| :--- | :---: | :---: | :--- | :---: | :--- |
| `16-BIT` / `16B-PACKED` | `0` | `0..1` | `plane-select << 23` (`8 MW` / half) | `16`-bit | 2 × 16-bit halves (`Plane=w<23>`, `MemWord=w<22:4>`, `Pix=w<3:0>`) |
| `8-BIT` / `PACKED` / `8B-PACKED` | `1` | `0..3` (R/G/B/A) | `plane-select << 22` (`4 MW` / comp.) | `8`-bit (`(unsigned-byte 8)`) | 4 components × 4 MW (`16 MB` stride between R, G, B, A planes; `Plane=w<23:22>`, `MemWord=w<21:3>`, `Pix=w<2:0>`) |
| `4-BIT` / `4B-PACKED` | `2` | `0..7` | `plane-select << 21` (`2 MW` / nibble) | `4`-bit | 8 nibble groups (`Plane=w<23:21>`, `MemWord=w<20:2>`, `Pix=w<1:0>`) |
| `2-BIT` / `2B-PACKED` | `3` | `0..15` | `plane-select << 20` (`1 MW` / pair) | `2`-bit | 16 pairs of 2-bit slices (`Plane=w<23:20>`, `MemWord=w<19:1>`, `Pix=w<0>`) |
| `PIXEL` | `4` | `0` | `0` | `32`-bit (`fixnum`) | Full 32-bit RGBA pixel per word (`MemWord=w<23:5>`, `Pix=w<4:0>`; `<7:0>` R, `<15:8>` G, `<23:16>` B, `<31:24>` A) |
| `STRIP` *(ASQ-only)* | `5` | — | ASQ 27-bit addr | `1..32` px/cycle | **ASQ & Framegrabber only**: writes 1..32 consecutive pixels/cycle using First Edge (`addr<4:0>`), Last Edge (`ADDR-GEN-LAST-ADDR<4:0>`), `X-BACKWARDS<19>`, and `uMEM/DP<1:0>` |
| `8-BIT-COMPONENT` | `6` | `COMP<1:0>` | `0` | `8`-bit replicated 4× | Uses Pixel address split + `COMP-ADDR<1:0>` (`DISPLAY-MEMORY-MODE<7:6>` for VME, `ADDR-GEN-CTRL<23:22>` for ASQ); replicates 8-bit component byte 4× on reads & writes |
| `16-BIT-COMPONENT` | `7` | `COMP<1>` | `0` | `16`-bit replicated 2× | Uses Pixel address split + `COMP-ADDR<1>`; replicates 16-bit halfword 2× on reads & writes |
| `PLANE` | `11` (`#o13`) | `0..31` | `plane-select << 19` (`512 KW` / plane) | `1`-bit (`(unsigned-byte 1)`) | 32 bitplanes × 512 KW (`Plane=w<23:19>`, `MemWord=w<18:0>`; bitplane `0` at offset `0`; used by `framethrower-ccu-console`) |
| `FILL-EXPAND` / `-MASK` / `-INVERSE` | `13..15` (via Mode 0) | `0` | `0x80000` / `0x100000` / `0x180000` | `1`-bit (or `4`-bit) | Located inside `MODE-0` (`FILL/DP-ACCESS = 1`, `MemWord=w<18:0>`); in ASQ, `FILL-MASK`/`FILL-INVERSE` cannot use page mode and supply `st` data during the `RAS` cycle |
| `LOGICAL-PIXEL` | `1` (1-board) / `4` (multi) | `0` | `0` | `8`-bit (1-board) / `32`-bit (multi) | Alias: maps to `8-BIT` when `number-of-photons == 1`, else `PIXEL` |

> **Pixel Order, Row Span & `4K×2K` Address Holes**:
> - In `8-BIT` / `PIXEL` modes, pixels are laid out linearly in row-major order with a power-of-two / aligned **row span** computed by `FT::SPAN-FOR-WIDTH` (typically **`2048`** pixels for `1280×1024`, or `1024` for `640×480` / NTSC; `INITIALIZE-SCREEN` defaults span to `0x800` = `2048` if unfolded, `0x800 << 2` = `8192` bytes).
> - In `PLANE` mode (1-bit per pixel), each 32-bit VME word packs 32 horizontal pixels (**LSB-first**, bit 0 = leftmost pixel, matching Ivory `art-1b` bit-array order with `:shuffle :none`).
> - **`4K×2K` Address Holes**: Because a Photon board populates half (`4K×2K` = 8M pixels = 256K 32-pixel words) of the 16M-pixel (`4K×4K`) logical addressing space, unused addresses appear in the upper half (`A<25> = 1` / `w<23> = 1`) in Pixel/Component modes and as **regular holes where `MemWord<18> = 1`** in Plane/Packed modes.
> - **Per-Board ASQ Isolation**: While the VMEbus merges all installed Photon boards on the backplane, each board's **ASQ reads and writes only its own 8 bitplanes** (e.g., board 0 sees only `<7:0>` in Pixel mode; reads of another board's planes return unpredictable bits).

### 4.8 Microcode Memory (`MICROCODE-BANK-0` / `-1`) & ASQ 27-Bit Local Device / DMA Space

Confirmed from `(FLAVOR:METHOD WRITE-MEMORY BOARD)` and `READ-MEMORY` (`basic.ibin:1555–1754`) and Photon local-bus documentation:
- Photon microcode SRAM holds **32K × 56-bit** words (`0x0000..0x7FFF`):
  - `MICROCODE-BANK-0 + addr` (`+0x00880000 + addr`) ← `(ldb (byte 32 0) W)` (`<31:0>`).
  - `MICROCODE-BANK-1 + addr` (`+0x008C0000 + addr`) ← `(ldb (byte 24 32) W)` (`<55:32>` in `<23:0>`).
- **Live VME & ASQ Access**: VMEbus reads and writes to microcode SRAM while the ASQ is running are legal (generating hardware `STALL` stealing **2 ASQ cycles** per 32-bit transfer). The ASQ can also read and write its own microcode SRAM (incurring 2 wait states).
- **ASQ 27-Bit Local Device & DMA Address Map**: Whereas VMEbus supplies 20 local-device address bits, the ASQ supplies **27 local-device address bits (`A<26:0>`)**, adding hardware **VDP DMA** and **RAMDAC DMA** spaces that copy Scratchpad words directly into VDP/RAMDAC registers on read (writes to DMA spaces have no effect):

| ASQ Local Word Address `<26:0>` (Octal) | Hex Base | Device / Function |
| :---: | :---: | :--- |
| `000000000..000077777` | `0x0000000` | **Scratchpad SRAM** (`32 KW`, fast local read: `+3` cycles) |
| `001000000..001001700` | `0x0040000` | **Local Control Registers** (fast `+3` cyc; RAMDAC/VDP/Video regs slow `+4` cyc) |
| `002000000..002077777` | `0x0080000` | **ASQ Microcode Bank 0** (`<31:0>`, fast read `+3` cyc, self-write 2 wait states) |
| `003000000..003077777` | `0x00C0000` | **ASQ Microcode Bank 1** (`<55:32>`, fast read `+3` cyc, self-write 2 wait states) |
| `200000000..200077777` | `0x2000000` | **VDP DMA Space** *(slow, max 1/2 cyc)*: reading Scratchpad writes low 8 bits to VDP reg `addr<2:0>` (every 8th Scratchpad word) |
| `400000000..400077777` | `0x4000000` | **RAMDAC DMA Space (`C1=1, C0=0` → `RAMDAC-CONTROL-2`)** *(slow, max 1/2 cyc)*: reading Scratchpad writes 32-bit word to RAMDAC alternate color palette (`0x000..0x0FF`), overlay palette (`0x100..0x11F`), or control registers (`0x200..0x20C`, auto-inc) |
| `600000000..600077777` | `0x6000000` | **RAMDAC DMA Space (`C1=1, C0=1` → `RAMDAC-CONTROL-3`)** *(slow, max 1/2 cyc)*: reading Scratchpad writes 32-bit word to RAMDAC primary color palette (`0x000..0x3FF`, auto-inc) |

> **RAMDAC/VDP DMA Read FIFO & Bit-25/`C0` Resolution**: Data read from Scratchpad during RAMDAC/VDP DMA also enters the ASQ's 3-word read pipeline FIFO (`+4` cycles later). Microcode may either drain each word with `ld` or allow the FIFO to overflow during the DMA burst and reset it afterward with **three `ld` instructions at least 4 cycles after the last DMA read** (confirmed in `PHOTON-MAIN:DMA-TO-RAMDACS`). Empirical disassembly of `PHOTON-MAIN:DMA-TO-RAMDACS` (`@#x60AA` in Rev 1 `[74]` and Rev 2 `[75]` of `microload-74.ibin`) cross-checked with the Brooktree `Bt461` datasheet Table 1 resolves the minor spec prose discrepancy: **`addr<25>`** (not bit `24`; `mhwhi r7, #x0600` / `#x0400`, zero uses of `#x05000000` across the entire 153,198-word corpus) directly drives RAMDAC **`C0`**, so `0x06000000` (`#o600000000`, `C0=1`) targets `RAMDAC-CONTROL-3` (primary color palette, loaded first by `DMA-TO-RAMDACS`) and `0x04000000` (`#o400000000`, `C0=0`) targets `RAMDAC-CONTROL-2` (alternate palette / overlay / config, loaded second).

### 4.9 Scratchpad Memory Map (`+0x00800000`, `32K × 32-bit` = `128 KiB`)

Extracted verbatim from `command-queue.ibin` (`DEFCONSTANT` forms in `command-queue-forms.txt`). The full **32 KW** SRAM is shared by the VMEbus, the ASQ, and the optional TI `TMS34082` FPU (which uses Scratchpad starting at `0x0000` for both program instructions and data):

| Word Offset (Hex) | Constant Name | Size (Words) | Purpose |
| :---: | :--- | :---: | :--- |
| `0x0000..0x0FFF` | **`*FPU-SCRATCH*`** | `4096` | Optional TI `TMS34082` program + data scratch / transformation matrices (execution starts at `0x0000`) |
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
| `0x405C..0x7FFF` | **`*USER-SCRATCH*`** | `16292` | User/extended scratchpad area (full 32 KW SRAM) |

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

### 7.4 Sync Engine (`EXT1`), VDRAM Shift-Register Transfers & Framegrabber (`EXT2`)

- **Per-Scanline Sync-Interrupt Cadence (`EXT1`)**: The ASQ Sync Engine is a 10-bit counter clocked by **ASQ Video Clock = Pixel Clock / 4** (supporting up to 4096 pixel clocks per sync period), reset to `0` on the leading edge of `SYNC` (`counter == SYNC ON`). It generates `SYNC`, `BLANK`, and `INTR` using double-buffered AD-bus registers (`asq:sync-timing`: `SYNC ON<9:0>`, `SYNC OFF<25:16>`; `asq:blank-timing`: `BLANK ON<9:0>`, `BLANK OFF<25:16>`; `asq:sync-control`: `INTR ON<9:0>`, `VERTICAL FLAG<10>`, `RESET SYNC<11>` [set to `1` by `MAIN-CONTROL.MEM-RESET`], `SYNC TEST ENA<12>`; `asq:sync-test`: `<9:0>`). Every parameter is `(video_clocks - 1)` and takes effect on the next `SYNC ON`. `SYNC ON` has priority over `SYNC OFF`, and `BLANK ON` has priority over `BLANK OFF` (setting `BLANK OFF == BLANK ON` holds blanking continuously during VBLANK).
  - The leading edge of `INTR` (`counter == INTR ON`, typically start of HBLANK) sets a flip-flop asserting **Weitek `XL-8136` `EXT1` on every horizontal scanline** (and twice per line during 2H vertical equalization/serration pulses), cleared by **`uMISC = 3` (Sync Acknowledge)**.
  - The BIT (`VIDEO-BLOCK`) chain is walked entirely in ASQ sync microcode (not VDP hardware). On each scanline ISR, microcode loads the VDRAM shift registers, updates Sync Engine timing when entering/exiting VSYNC, and during VBLANK runs `*VERTICAL-QUEUE*` and RAMDAC/VDP DMA (§4.8).
- **VDRAM Shift-Register Transfers**: Each bitplane's 32 × 512-bit VDRAM shift registers hold a 16K-pixel row (4K pixels in folded mode). During HBLANK, sync microcode issues an explicit-RAS shift-register transfer interlocked with **`uNO-PREEMPT = 1`** (using non-shifting address modes: `addr<8:0>` = 32-pixel coarse tap [8-pixel folded], `addr<17:9>` = one of 512 16K-pixel rows; fine pan is via VDP `PAN`):
  - **Standard 3-cycle transfer** (Rev 1 & Rev 2): `uMEM/DP = #o05` (precharge) → `#o22` (RAS + DT/OE) → `#o32` (RAS + CAS + DT/OE, per `asq_mem_dp` §9.7.2 authoritative explicit-RAS bit order).
  - **Production 4-cycle split transfer** (Rev 2 / 2nd-gen 1 Mbit VDRAMs, allowing scanlines to cross 16K-pixel boundaries): `#o05` (precharge) → `#o22` with **`uMISC = 5` (DSF)** → `#o32` → `#o32`, where `addr<8>` selects which half of the shift register loads (the second CAS loads whichever half shifts out first; the shift register wraps at its end).
- **Digital Video Channel (DVC) & Framegrabber (`EXT2`)**: An external digitizer/AVP board feeds 32 bits/transfer (`80–120 MB/s`, 4× 8-bit pixels or 1× 32-bit folded pixel; 128 bits across 4 boards) into each Photon board's DVC input, split 4 bits per DP into a **192-pixel** shift-register/FIFO inside each DP. Every **64 pixels** (2 memory words), ASQ hardware automatically steals memory write cycles using DP Process `2` or `3` (`DP-ALU = #o125`, `SOURCE-DATA-SELECT = 1`), strip mode (`5`), and `FG-INC = 31` (`+32` pixels/write, 32-pixel horizontally aligned, no automatic 16K-row split). Five AD-bus registers control scanline addressing: `asq:fg-next-addr` (`<31:28>` mode=`5`, `<27>` DP proc `0=P2/1=P3`, `<26:0>` next addr; `<31:27>` not double-buffered), `asq:fg-curr-addr` (read returns `<31:27>` from Next + `<26:0>` Curr; **any write copies Next→Curr**), `asq:fg-next-count` (`<5:0>` writes − 1, up to 2048 px/line), `asq:fg-curr-count` (`<5:0>`; **any write copies Next→Curr**), and `asq:fg-inc` (`<4:0>` inc − 1, not double-buffered). When `CurrCount == 0`, after the final write, hardware inserts a precharge/RAS, reloads `Curr` from `Next`, and asserts **`EXT2`** to the `XL-8136` (cleared by **`uMISC = 7`**, Framegrabber Acknowledge).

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

#### Error Handshake & Timeout Recovery (`command-queue.ibin`)

Disassembly of `command-queue.ibin` (`WAIT-UNTIL-MICROCODE-DONE`, `MICROCODE-DONE?`, `ALLOCATE-FRAME`, `PUSH-FRAME`, `PUSH-FRAME-SELF`, `WAIT-WITH-TIMEOUT`, `PROCEED-FROM-TIMEOUT`, `%DESCRIBE-STATE`), `initialization.ibin` (`CHECK-AND-CORRECT-MICROCODE-ERROR`, `CLEAR-ERROR-FLAG`), and `microload-74.ibin` (`PC-ERROR @#x5C49`, `STACK-ERROR @#x67AF`, `MAIN-EXEC @#x710D`) establishes the exact host/ASQ error-reporting protocol:

- **No inline error-flag or VME-IRQ polling**: Neither `WAIT-UNTIL-MICROCODE-DONE` nor `ALLOCATE-FRAME`/`PUSH-FRAME*` inspects `*ERROR-FLAG*` (`0x405A`), `*ERROR-PC*` (`0x405B`), `ASQ-COMMUNICATION`, or any VMEbus interrupt. All host waits poll `*FRAME-POINTER*` (`0x403D`) inside `WAIT-WITH-TIMEOUT` (20-second default), which invokes `PROCEED-FROM-TIMEOUT` and signals restartable `FRAMETHROWER-TIMEOUT-ERROR` (`:CONTINUE-WAITING`, `:RESET-FRAMEBUFFER`, `:IGNORE`, `:DESCRIBE-FRAMEBUFFER-STATE`).
- **`CHECK-AND-CORRECT-MICROCODE-ERROR` semantics** (invoked by `:DESCRIBE-FRAMEBUFFER-STATE` / `%DESCRIBE-STATE`):
  - `*ERROR-FLAG* == 1` (`PC-ERROR` from ASQ): reports `"PC error at address ~d"` using `*ERROR-PC*`, and resets host `QUEUED-FRAME-POINTER = 0x2000` (assuming ASQ restarted via `RESET-CONTINUED` → `MAIN-EXEC`).
  - `*ERROR-FLAG* == 2` (`STACK-ERROR` from ASQ): reports `"STACK error in ~a @ offset ~d"` resolving `*ERROR-PC*` as a microcode PC.
  - `*ERROR-FLAG* >= 3` (any other non-zero value): prints the raw integer under `"Microcode detected errors:"`, clears `*ERROR-FLAG*`/`*ERROR-PC*`, leaves `QUEUED-FRAME-POINTER` untouched, and `%DESCRIBE-STATE` then reads `FP = scratchpad[0x403D]` and `op = scratchpad[FP]` to print the failing `*UCODE-EXTERNALS*` symbol name.
- **HLE unimplemented-opcode contract**: Because every unimplemented stock opcode (`21..250`, `268..274`, `279..288`) is `>= 3`, HLE writes `*ERROR-FLAG* = op` (`0x405A`) and `*ERROR-PC* = fp` (`0x405B`) across active boards, keeps `*FRAME-POINTER*` (`0x403D`) parked at `fp` without overwriting `scratchpad[fp]`, and does **not** touch `ASQ-COMMUNICATION` or assert VMEbus IRQs. Genera exits the 20s wait cleanly into `FRAMETHROWER-TIMEOUT-ERROR`, where `:DESCRIBE-FRAMEBUFFER-STATE` identifies the exact opcode and `:RESET-FRAMEBUFFER` recovers the board cleanly.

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
> Direct visual inspection of Peter Paine's archived high-resolution Photon board photograph (`photos/xl/DSC_7954-photon.jpg`, a Rev 1 board since `S/N 388 < 400`), cross-checked with Symbolics' Photon hardware specifications, confirms the exact physical chip architecture:
> - **ASQ Processor Core (12 MHz production / 10 MHz prototype)**: **`Weitek XL-8136`** (`080-GCD`, 32-bit Program Sequencing Unit / PSU) + **`Weitek XL-8137`** (`080-GCD`, 32-bit Integer Processing Unit / IPU, 36×32 register file `R0..R31` + `R28P..R31P`), clocked via a 24 MHz oscillator (÷2 = 12 MHz), paired with `32K × 56-bit` microcode SRAM and `32K × 32-bit` Scratchpad SRAM.
> - **Optional FPU Socket**: An empty **144-pin PGA socket** adjacent to the DP array/P3 accepts a **Texas Instruments `TMS34082`** 64-bit IEEE-754 floating-point graphics processor running in host-independent mode out of Scratchpad SRAM (`0x0000`).
> - **Custom Symbolics / LSI Logic "Iguana" ASICs**: **1× `PHOTON ASQ`** companion PGA (Difference Engine, Address Generator, DP Address Generator, Pixel Multiplier, Framegrabber counters, and Sync/Blank Timing), **8× `L1A3686 PHOTON DP`** PGAs (2×4 array — 8 Drawing Processors), and **2× `L1A3707` (`P/N 116220`) `PHOTON VDP`** gold-lid PGAs (Video Display Processors).
> - **Video Output, VRAM & Clocking**: **32× 1 Mbit VDRAM ZIPs** (8 MiB, 8 bitplanes × 256K 32-px words), **4× Brooktree `Bt462KG135`** 135 MHz 8-bit RAMDACs (`Bt461` in the architectural spec; 5× 256×32-bit LUTs), **1× Brooktree `Bt438KC`** clock generator DIP, **4× WSI PLCCs**, and `ECLDM-10/15/40` delay lines.

---

### 8.4 Decoded 56-Bit ASQ Microinstruction ISA (`Weitek XL-8136` + `XL-8137` + Photon Bank 1)

Combining the confirmed `Weitek XL-8136` / `XL-8137` silicon with Weitek's `XL-Series Overview` (Apr 1988), `XL-8136`/`XL-8137` datasheets, and Symbolics' Iguana/Photon ASQ specifications resolves the entire 56-bit dual-bank microinstruction format (`tools/ivasm/src/arch/framethrower/xl8000.lisp`, CLI `tools/ivasm/bin/ivasm disasm-asq`):

- **`MICROCODE-BANK-0` (`+0x00880000`, `<31:0>` = `uCBUS<31:0>`)**: Standard **32-bit Weitek `XL-8136` (PSU) + `XL-8137` (IPU)** instruction word:
  - **Long format**: `bsr imm28` (`0001`), `sob imm24` (`0x01`), `br imm24` (`0x02`), `brp imm24` (`0x03`), and `0x00` intrasystem transfers (`push`/`pop`/`peek`, `rfi0`, `trap`, `mov ra <-> .tim/.ssr/.iea/.ifa/.brk/.ibr`, and `mov ra <->` external Photon ASQ AD-bus registers).
  - **Short format**: Upper 8 bits (`<31:24>`) carry the `XL-8136` sequencer opcode (`cont 0x06`, `brc` short conditional branch `bf`/`bt 01 c imm5` and `bfpf`/`bfpt` where `c=0` branches on false `cond=0` and `c=1` branches on true `cond=1`, `shbr 100 imm5`, `shsob 001 imm5`, `loop 0x07`, `endloop.f`/`endloop.t 0x08/0x0C` [and `endloop.fpf`/`endloop.fpt`], `st 0x09`, **`bsrstk 0x0A`**, `ovneut 0x0B`, `rts 0x0D`, `brstkp 0x0E`, `ovneuti 0x0F`, `rfi1 0x04`, `revneut 0x05`, `ld 110 rd`) executed in parallel with a 24-bit `XL-8137` operation (`<23:0>`: 3-address ALU, logical, field deposit/merge/extract, address generation, byte align, multiply/divide, `.psr`/`.adr`/`.am`/`.al`/`.flr`/`.sar`, and `swbank` swapping `r28..r31 <-> r28p..r31p`).
  - **Coprocessor `cop` (`uCBUS<23:21> = 111`, `<10> = 0`) = 4-Way `FPCN` Condition Mux**: Photon has **no Weitek coprocessor** (`ldc`/`stc` are unused). Instead, **`uCBUS<20:19>`** selects one of four hardware condition sources routed to the `XL-8136` `FPCN` input (tested by `bfpf`/`bfpt`/`endloop.fpf`/`endloop.fpt`):
    - `0` (`#xE00000`): **Interboard Data Bus Source Ready** (RX FIFO non-empty)
    - `1` (`#xE80000`): **Interboard Data Bus Destination Ready** (TX can send)
    - `2` (`#xF00000`): **Difference Engine Sign** (`DiffEngAcc<15>`)
    - `3` (`#xF80000`): **FPU `COINT`** (TI `TMS34082` interrupt/completion status; used 70× in `microload-74.ibin`)
  - **Corpus & Diagnostic Validation**: Disassembling all **344 records** of `microload-74.ibin` (`153,198` total ASQ words — including `29,879` words / `378` symbols in Rev-2 `PHOTON-MAIN:%Default` and all **248 `PHOTON-DIAGNOSTICS:*` self-test routines**) plus `ifep/i328-framethrower.sync.~1~` (`418` words) yields **`0` unknown instructions (`100.0%` decoded)**.

#### `MICROCODE-BANK-1` (`+0x008C0000`, `<23:0>` = `uInstruction<55:32>`) Exact Horizontal Control Fields

| Bank 1 Bits | uInst Bits | Official Field | Exact Hardware Semantics |
| :---: | :---: | :--- | :--- |
| `<5:0>` | `<37:32>` | **`uMEM/DP<5:0>`** | Display memory & DP control (`<5:4>`: `0`=Misc, `1`=Explicit-RAS, `2`=CAS-read, `3`=CAS-write; see below). **Overridden as 5-bit AD-bus write register address (`#o100 \| <4:0>`) when `Bank 1<23> = 1`** (memory/DP becomes nop). |
| `<6>` | `<38>` | **`uNO-PREEMPT`** | Inhibits external interrupts (`EXT1`/`EXT2`/`EXT4`, not internal timer/traps); elevates ASQ memory arbiter priority to #3 (over FG/new-refresh/VME); overrides `MAIN-CONTROL.RUN = 0` and `SINGLE-STEP` (still overridden by `ASQ-RESET`). **Hard limit: `<= 4` consecutive cycles** (protects framegrabber). |
| `<13:7>` | `<45:39>` | **`uPIXEL-PATH<6:0>`** | `<13:11>` (`<6:4>`) Multiplier Input Bus Source (`0`=AD Bus or Mult Rounded Prod via `#o130`/`#o131`, `1`=DP Src FIFO, `2`=DP Mask FIFO, `3`=DP Dst FIFO, `4`=all 0s, `5`=all 1s `0xFF`, `6`=DP Draw Data Reg, `7`=Interboard Data Bus RX FIFO — `1`=Src / `2`=Mask / `3`=Dst empirically confirmed via `RECTANGLE-TO-INTERBOARD`, `Dp-Address-Generator-Ram/Fifo-Address-Test`, and `Pixel-Pipe-Test` in `microload-74.ibin`); `<10>` (`<3>`) clock Multiplier Input Bus into DP external mask reg; `<9>` (`<2>`) write Multiplier Input Bus to Interboard Data Bus; `<8:7>` (`<1:0>`) Multiplier Dest (`0`=nop, `1`=FG, `2`=BG, `3`=Matte — any non-zero load asserts `ADVANCE PIPE`). |
| `<15:14>` | `<47:46>` | **`uPIXEL-PIPE<1:0>`** | Advance popped DP RAM/FIFO data from elastic `Pixel Path Buffer FIFO` (`0`=nop, `1`=Src&Dst, `2`=Mask, `3`=All 3). |
| `<16>` | `<48>` | **`uDP-ADDR-GEN`** | Supply 8-bit DP Addr Gen Acc as DP address (on non-RAS `uMEM/DP` ops) & increment Acc by DP Addr Inc at cycle end. *(Quirk: cannot drive DP Addr during `RAS`, yet asserting `uDP-ADDR-GEN` during `RAS` still increments Acc!)* |
| `<17>` | `<49>` | **`uDIFF-ENG`** | Step 16-bit Difference Engine Acc (`+Op0` if `Acc<15>=0`, else `+Op1`); also clocks DP `DrawData <= DrawData + DrawDataInc + Acc<15>` when `DRAW-DATA-CONTROL<1> = 1`. *(Sub-cycle order: updates **before** VRAM write, **after** Pixel Path read.)* |
| `<20:18>` | `<52:50>` | **`uMISC<2:0>`** | **3-bit enum** (NOT separate bits): `0`=nop, `1`=Local Device Write (`adr` at `n`, `uMISC=1`+`st` at `n+1`), `2`=Local Device Read (`adr` allowed at `n`), `3`=Sync Ack (`EXT1`), `4`=Bus IRQ Ack (`EXT4`), `5`=Display Mem DSF (split shift-reg transfer), `6`=Soft Matte to D-Bus (drives 8-bit `SOFT-MATTE-SUM` from AD bus onto 8137 D-bus on CAS-write cycle), `7`=Framegrabber Ack (`EXT2`). |
| `<21>` | `<53>` | **`uADDR-GEN`** | **1-bit** Memory Address Generator enable (substitutes 32-bit Addr Gen Acc for `ASQ AD Reg`, advances Acc & decrements 16-bit `COUNT` per `ADDR-ADV-CTRL<17:16>`: `0`=never, `1`=after CAS-wr, `2`=after CAS-rd, `3`=always). `AUTO-STOP-ENA<20> & COUNT<15> & uADDR-GEN` inhibits `uMEM/DP` & Acc update (NOT `uDIFF-ENG`). |
| `<22>` | `<54>` | **`(spare)`** | Officially spare (`0` uses across all 153,198 words of `microload-74.ibin`). |
| `<23>` | `<55>` | **`uALT-AD-BUS-ADDR`** | `1` = single-cycle write of `XL-8137` ALU output to AD-bus register `#o100 \| uMEM/DP<4:0>`, overriding `uCBUS` AD-bus function and suppressing `uMEM/DP` (used 2,838× in `microload-74.ibin`). |

#### `uMEM/DP<5:0>` Four-Group Command Encodings

- **`<5:4> = 0` (Misc; all codes except `3`/`4` act as VDRAM precharge)**: `0` = nop (only code not contending for VRAM/DP); `1` = Write DP Reg (6-bit addr); `2` = Read DP Reg (`+3` cyc to `ld`); `3`/`4` = RAS; `5` = Precharge (contends without RAS/CAS); `6`/`7`/`#o10`/`#o11` = Reset Src / Mask / Dst / All RAM/FIFOs *(must be `>= 3` cyc after last push)*; `#o12`/`#o13`/`#o14` = Pop Src&Dst / Mask / All RAM/FIFOs *(must be `>= 3` cyc after last push; Src & Dst cannot POP independently; POP forbidden during `RAS`)*; `#o15..#o17` = spare.
- **`<5:4> = 1` (Explicit-RAS)**: Authoritative bit order (per `asq_mem_dp` §9.7.2 table, empirically confirmed in `microload-74.ibin` sync code `#o22`/`#o32`): `<3> = CAS`, `<2> = WE/WB`, `<1> = DT/OE`, `<0> = n.u.` *(Note: `asq_proc` §8.2.2 swaps `<2>`/`<1>` in its prose summary, and `sync` §11.1 has `#o26` octal typos; silicon executes `#o22` = RAS+DT/OE and `#o32` = RAS+CAS+DT/OE.)*
- **`<5:4> = 2` (CAS-Read)**: `#o01`/`#o02`/`#o03` = Push Src / Mask / Dst RAM/FIFO (Src/Mask barrel-shifted + `IGNORE-FIRST-PUSH`), `#o10..#o17` = Drive Bus (`+3` cyc to `ld`), `0`/`4..7` = spare.
- **`<5:4> = 3` (CAS-Write)**: `<3>` = Pop Src&Dst (post-write), `<2>` = Pop Mask (post-write), `<1>` = Enable First Edge (strip mode), `<0>` = Enable Last Edge (strip mode; ORed with `ADDR_GEN_COUNT == 0` when `AUTO_STRIP_MODE_ENA<21> & uADDR-GEN`). *(Must be `>= 3` cyc after last push to any used FIFO.)*

#### ASQ Read Data Path FIFOs, Wait States, Arbiter Priority & Pixel Multiplier Pipeline

- **Dual 3-Word Read FIFOs (`CA<31>`)**: `XL-8136` microaddress bit **`<31>` (`ASQ INTR LEVEL`)** selects between **two independent 3-word read data path FIFOs** (base code vs. ISR, avoiding pipeline save/restore on interrupts). All VRAM CAS-reads (`+3` cyc), DP reg reads (`+3` cyc), fast local reads (Scratchpad, Control Regs, Microcode: `+3` cyc), and slow local reads (RAMDAC, VDP, Video Backtiming/Config, VDP/RAMDAC DMA: **`+4` cyc**) push into the active FIFO and are popped by `XL-8137 ld`. Up to 3 reads may be pipelined before `ld`; each FIFO is flushed by three `ld`s `>= 4` cycles after the last read.
- **Hardware Hazards**: (1) No local-device `uMISC` may immediately follow a slow local-device request; (2) a local-device read must NOT start on the cycle immediately after a VRAM/DP read; (3) **`XL-8137` Silicon Bug**: an `ABORT` during `div` corrupts the quotient (division must set `uNO-PREEMPT = 1` with no mem/DP/P3/post-local-dev conflicts); (4) `uNO-PREEMPT` must not exceed 4 consecutive cycles and must never be set on Interboard Data Bus ops.
- **Wait States (`STALL`/`ABORT`/`NEUT`) & 7-Level Memory Arbiter Priority**: `STALL` occurs on VME or ASQ microcode SRAM access; `ABORT` occurs on `uMEM/DP` contention, automatic 2-cycle page-mode breakout (row/plane/mode/DP-process change or preemption), post-`uMISC=1/2` VME local-bus contention, Interboard Bus contention/FIFO stall (`>= 2` wait states), or `RUN = 0` without `uNO-PREEMPT`. Memory arbiter priority (highest to lowest): **(1)** in-progress refresh, **(2)** in-progress VME if `BUS-GRANT-NO-ACK-PRI`, **(3)** ASQ with `uNO-PREEMPT`, **(4)** Framegrabber, **(5)** new refresh, **(6)** VMEbus, **(7)** normal ASQ.
- **Pixel Data Path & Multiplier Pipeline**:
  - *DP Pixel Pipeline*: Cycle `n` `POP` + `DP Addr = A` → `n+1` DP latches POP/Addr → `n+2` `uPIXEL-PIPE` `ADV` (pops 1-word elastic `Pixel Path Buffer FIFO`) → `n+3` pixel `A` valid on the 8-bit `Multiplier Input Bus`.
  - *Pixel Multiplier*: Any write to `FG`, `BG`, or `MATTE` (`uPIXEL-PATH<1:0>`) asserts `ADVANCE PIPE`. Stage 1 (1 advance after last input): `prod = (FG - BG) * MATTE` (9-bit signed × 8-bit unsigned = 17-bit signed) readable as `asq:pix-mult-prod` (`<15:0>` low 16b, `<31>` sign bit `<16>`). Stage 2 (2 advances after last input): sign-aware `/254` rounding (`asq:pix-mult-prod-fudged`: `rounded = ((prod + ((prod >> 7) & 0x1FF) + (prod < 0 ? 0xFF00 : 0)) >> 8) & 0xFF`, plus delayed sign in `<31>`) and `asq:soft-matte-sum` (`<7:0> = (rounded + bg_d2) & 0xFF`, also drivable onto 8137 D-bus via `uMISC = 6` on a CAS-write cycle). `asq:pix-mult-prod-to-in` latches the combinational rounding output 1 stage early (valid next cycle, overriding `asq:pix-mult-in` written 1 cycle prior).
  - *Interboard Data Bus*: 8-bit P3 backplane bus (up to 8 Photon boards, `12 MB/s`, write-only initiation, point-to-point or broadcast via `INTERBOARD-CONTROL`), stalling ASQ for `>= 2` wait states on contention/full target RX FIFO/empty local RX FIFO (0 wait states when `ASQ-INTERBOARD-ENABLE = 0` or target absent/disabled). Cross-board Z-buffering feeds all-1s/all-0s from a Z-buffer board onto the Interboard Data Bus into standard Photons' DP external mask register (`uPIXEL-PATH<3> = 1`).

#### Photon ASQ Companion ASIC External Register Map (`XL-8136` `extn` + `<10:8>` / `uALT-AD-BUS-ADDR`)
Extracted directly from `READ-*` and `WRITE-*` routines in `PHOTON-MAIN:%Default` (`0x002..`/`0x003..` write `ext = 24..27`, `0x006..`/`0x007..` read `ext = 16..19`, 5-bit register index `((ext & 3) << 3) | ((word >> 8) & 7)`). **1-cycle write pipeline**: AD-bus register writes take effect at the end of the *following* cycle (immediate read sees old value; exceptions: Sync Timing double-buffering on `SYNC ON`, and `pix-mult-prod-to-in`).

| Index (Hex / Oct W) | Access | Register Name (`ivasm disasm-asq`) | Functional Unit |
| :---: | :---: | :--- | :--- |
| `0x00` (`#o100`) | R/W | `asq:sync-control` | Sync Timing (`INTR ON<9:0>`, `VERTICAL<10>`, `RESET-SYNC<11>`, `TEST-ENA<12>`) |
| `0x01` (`#o101`) | W | `asq:sync-test` | Sync Timing (`<9:0>` test counter load) |
| `0x02` (`#o102`) | R/W | `asq:sync-timing` | Sync Timing (`SYNC ON<9:0>`, `SYNC OFF<25:16>`) |
| `0x04` (`#o104`) | R/W | `asq:blank-timing` | Blank Timing (`BLANK ON<9:0>`, `BLANK OFF<25:16>`) |
| `0x05` / `0x06` / `0x07` | W / R/W / W | `asq:diff-op0`, `asq:diff-acc`, `asq:diff-op1` | Difference Engine (16-bit) |
| `0x08` | R | `asq:ad` | ASQ AD Bus Readback |
| `0x09..0x0C, 0x0E` | W / R/W | `asq:addr-gen-{op0,ctrl,op1,acc,last-edge}` | Address Generator (32-bit Acc + 16-bit Count + Auto-Stop/Strip) |
| `0x10` / `0x11` | R/W / W | `asq:dp-addr-acc`, `asq:dp-addr-inc` | DP Address Generator (8-bit) |
| `0x12, 0x14..0x17` | R/W / W | `asq:fg-{inc,curr-addr,next-addr,curr-count,next-count}` | Framegrabber Counters (double-buffered `<26:0>` & `<5:0>`) |
| `0x18..0x1A, 0x1C` | R/W | `asq:soft-matte-sum` (R), `asq:pix-mult-{in,prod-to-in,prod,prod-fudged}` | Pixel Multiplier / Soft-Matte |
| `0x1E` (`#o136`) | R/W | `asq:bus-comm` | VME `ASQ-COMMUNICATION` (`<3:0>` ASQ R/W, `<7:4>` Bus RO) |
| `0x1F` (`#o137`) | W | `asq:refresh-cnt-reset` | Resets DRAM `REFRESH-COUNT` |
| `ext=31` | R | `asq:ila` | Interrupt Load Address |

#### Representative Disassembly (`tools/ivasm/bin/ivasm disasm-asq microload-74.ibin --record 75`)
```asm
; --- RESET @#x5C5D (len 7) ---
  #x5C5D: 06E00000 000000  nop
  #x5C5E: 06400010 000000  ldhi r0, #x0010
  #x5C5F: 0660F800 000000  mhwhi r0, #xF800
  #x5C60: 00204000 000000  mov r0, .ssr
  #x5C61: 065E0000 000000  ldhi r30, #x0000       ; r30 = scratchpad base 0
  #x5C62: 020014BE 000000  br #x7120 <RESET-CONTINUED> ; enter *MAIN-QUEUE* dispatch loop
  #x5C63: 0DDE403D 000000  rts ; adr r30+#x403D

; --- EXECUTE-WAIT @#x1C07 (len 2) ---
  #x1C07: 069FFA1F 000000  addi r31, r31, -1      ; back up *FRAME-POINTER* (r31) to re-poll slot
  #x1C08: 0DDE403D 000000  rts ; adr r30+#x403D

; --- EXECUTE-INDIRECT @#x70FE (len 15) ---
  #x70FE: 06FFFC81 080000  adrai r31, r31+(1)  [b1=#x080000: loc-rd]
  #x70FF: 06DE403D 000000  adr r30+#x403D
  #x7100: 06E00000 000000  nop
  #x7101: DFE00000 000000  ld r31                 ; load new *FRAME-POINTER* target
  #x7102: 09BFFB1F 040000  st ; mov r31, r31  [b1=#x040000: loc-wr]
  #x7103: 06FFFC81 080000  adrai r31, r31+(1)  [b1=#x080000: loc-rd]
  #x7104: 06E00000 000000  nop
  #x7105: 06E00000 000000  nop
  #x7106: DDE00000 000000  ld r29                 ; load next opcode
  #x7107: 001D0000 000000  push r29
  #x7108: 423D525D 000000  bf #x710A <EXECUTE-INDIRECT+#xC> ; ext r29, r29[9,10]
  #x7109: 02FFEB40 000000  br #x5C49 <PC-ERROR>
  #x710A: 0AE00000 000000  bsrstk                 ; dispatch entry-table[opcode] via XL-8136 stack call
  #x710B: 09BFFB1F 040000  st ; mov r31, r31  [b1=#x040000: loc-wr]
  #x710C: 0DDE403D 000000  rts ; adr r30+#x403D
```

### 8.5 Verification Confidence Matrix

| Subsystem / Interface | Confidence Level | Evidence Basis |
| :--- | :--- | :--- |
| **Weitek `XL-8136` / `XL-8137` ISA & `MICROCODE-BANK-1` `<23:0>`** | **Primary Spec + Corpus-Verified** | Weitek `XL-8136`/`XL-8137` datasheets, Photon ASQ specs, and `100.0%` decode (`153,198/153,198` words across all 344 records of `microload-74.ibin` + `418/418` words of `i328-framethrower.sync.~1~`; `0` unknown). |
| **Pixel Path `uPIXEL-PATH<6:4>` (`1`=Src, `2`=Mask, `3`=Dst) & `/254` Multiplier Rounding** | **Primary Spec + Diagnostic-Verified** | Confirmed directly against `RECTANGLE-TO-INTERBOARD`, `Dp-Address-Generator-Ram/Fifo-Address-Test`, `Pixel-Pipe-Test` (exact match across all pipe-advance checks), and `Pixel-Mult-Test` (exact match across all 6 `/254` test vectors) in `microload-74.ibin`. |
| **RAMDAC DMA Address Bit `25` & `C0` Polarity (`0x04000000`=`CTRL-2`, `0x06000000`=`CTRL-3`)** | **Datasheet + Microcode-Verified** | Confirmed directly against Brooktree `Bt461` Table 1 and `PHOTON-MAIN:DMA-TO-RAMDACS` (`@#x60AA`, `mhwhi r7, #x0600` / `#x0400`, zero uses of `#x05000000`). |
| **VME Address Map, Local Regs, DP/Fill Modes, BIT Scanout, `*MAIN-QUEUE*` & OQ3 Error Handshake** | **Driver + Microcode-Verified** | Disassembled from all 16 Genera 8.3 `.ibin` FrameThrower drivers (`probe`, `basic`, `initialization`, `command-queue`, `interface-routines`, `screen`, etc.) and live-tested in Genera 8.3 (1-board CCU + 4-board dual-head). |
| **Optional `TI TMS34082` FPU Daughterboard (`PHOTON-FPU:*` `[76..95]`)** | **Datasheet + Corpus-Verified** | TI `TMS34082 Designer's Handbook` (Rev A, May 1991) + `100.0%` decode of `CHECK-FOR-FPU` and all 20 `PHOTON-FPU:*` records (`7,977` code + `612` data words, `0` unknown). |
| **`Bt462` `ID-REG` (`0x200`) Readback Byte, Analog PLL/EEPOT & Physical VME Timing Jitter** | **Unverified on Physical `PCBA 170857`** | Unused by normal Genera initialization (`ID-REG` is diagnostic-only); physical board probe not yet performed. |

---

## 9. C11 Emulation Architecture & Status: Milestones 4a, 4b, and 4c (`vme_framethrower.c`)

All three FrameThrower milestones defined in [`docs/plans/color-graphics-plan.md`](../plans/color-graphics-plan.md) §6 are **implemented and live-verified** in pure ISO C11 in [`emu/src/ft/vme_framethrower.c`](../../emu/src/ft/vme_framethrower.c), supporting both **4-board** (`:FOUR-BOARD`, 4 Photon Rev 2 boards in slots `0..3` = Red/Green/Blue/Alpha, `MAIN-CONTROL.BABY-BACKPLANE = 1`, `4 × 8 MiB = 32 MiB` unified RGBA VRAM, per-board 10-bit RAMDACs, per-board 32 KW scratchpads and 2×32 KW microcode banks, global broadcast at `+0x00700000`) and **1-board** (`:SINGLE-BOARD`, slot `0`, 8 MiB VRAM, 8bpp unfolded / 32bpp folded) configurations, with MODE-0 DP/Fill windows, BIT scanout, a **41-opcode** `*MAIN-QUEUE*` Command-Queue HLE engine (including authentic P3 `INTERBOARD-TEST*` opcodes `4..6` and 11-word `INTERBOARD-MOVE` opcode `14`), and **v2 `VME0` sparse snapshots** supporting both 1-board (8 MiB) and 4-board (32 MiB) state.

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
   - **SLB switchpack (`emu/src/merlin/console_hw.c`)**: Dynamically returns **`0x17`** (bit `<0>` = 1 CCU attached, bit `<4>` = 1 Sony default) when FrameThrower CCU primary is enabled, vs **`0x06`** for the B&W monitor.
   - **MK48T02 NVRAM (`emu/src/merlin/nvram_mk48t02.c` + `emu/src/shell/main.c`)**: Bank 0 FEP options use the rotated-byte checksum (`0xFF` for blank options instead of invalid `0x00`), and auto-populate FrameThrower Sony CCU defaults (`type=2, sys=0, sync_ver=2, sync_num=1`, checksum **`0xED`**) when CCU primary is enabled with blank or non-FrameThrower NVRAM (preserving custom valid FrameThrower options, and restoring B&W defaults when CCU is disabled).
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

### 9.3 Milestone 4c — Accelerated Drawing: Shipped Command-Queue HLE & Planned ASQ LLE (`[DONE]` / Planned Milestone 4d)

| Criterion | **Command-Queue HLE** (Shipped in `vme_framethrower.c`) | **ASQ LLE** (Planned in [`framethrower-lle-design.md`](../designs/framethrower-lle-design.md)) |
| :--- | :--- | :--- |
| **Primary-Source Documentation** | **100% documented**: all 289 opcode numbers (`command-queue.ibin`) and exact argument layouts (`interface-routines.ibin`) recovered via `tools/ivasm/ unbin`. | **100% specified & decoded (`Weitek XL-8136` + `XL-8137` + `PHOTON ASQ` + 8× `L1A3686` DPs)**: all `MICROCODE-BANK-1<23:0>` fields, `uMEM/DP`, `uPIXEL-PATH`, dual `CA<31>` read FIFOs, per-scanline Sync `EXT1`, and `153,198 / 153,198` words of `microload-74.ibin` are completely resolved (§4, §7.4, §8.4). |
| **Coverage** | **41 `*MAIN-QUEUE*` opcodes implemented**: `1..8` (exec/sync/P3 `INTERBOARD-TEST*` `4..6`), `9..20` (`DRAW-LINE*`, `DRAW-RECTANGLE`, `DRAW-TRIANGLE`, `BITBLT`, 11-word P3 `INTERBOARD-MOVE` `14`, `BITBLT-CHAR*`, `BITBLT-STIPPLE*`, `DRAW-STRING*`), `251..254` (`DRAW-CIRCLE*`), `255..267` (`ADD-*`), and `275..278` (`ADD-CIRCLE*`). | Executes all **289 stock `*MAIN-QUEUE*` opcodes**, all **248 `PHOTON-DIAGNOSTICS:*` self-tests**, all **62 sync programs**, `*VERTICAL-QUEUE*`, and modified/custom homebrew microcode (Phase 2 adds optional **TI `TMS34082`** FPU). |
| **Role in Emulator** | **Legacy explicit rollback** (`--framethrower-mode hle`) and HLE↔LLE differential lockstep reference. | **Default execution mode** under `--framethrower-mode auto` (and explicit `--framethrower-mode lle`) for full S-Graphics, diagnostics, and hardware-transferable microcode development. |

**Shipped Architecture & Next Phase**: `emu/src/ft/vme_framethrower.c` ships **Command-Queue HLE** across Milestones 4a–4c (1-board CCU primary console at `0x00000000` with `--color-primary`, 4-board `:FOUR-BOARD` dual-head color system at `0x20000000`, and 41 accelerated `*MAIN-QUEUE*` opcodes). The follow-on **Milestone 4d** design — **[Full-Fidelity Symbolics FrameThrower (Photon Rev 2) Emulation](../designs/framethrower-lle-design.md)** — adds strict 4-board 56-bit ASQ LLE, ABI v6 (`VmeDeviceOps.peek`/`.on_rebind`), extended `IvoryCheckpoint` COW rewind, and Phase 2 opt-in **TI `TMS34082`** FPU emulation while preserving the 41-opcode HLE as the default stock-microcode fast path.

---

## 10. Open Items (`TBD`)

1. **56-bit ASQ Microinstruction ISA & Companion ASIC Semantics — `[RESOLVED]`**: Completely resolved from Symbolics' Iguana/Photon programmer's model specifications, board photography (`PCBA 170857`), and `microload-74.ibin` (§4.6–§4.8, §7.4, §8.4). See [`../designs/framethrower-lle-design.md`](../designs/framethrower-lle-design.md) for the Phase 1 LLE implementation plan.
2. **Optional `PHOTON-FPU:*` Daughterboard (`TI TMS34082`) Scratchpad Microcode**: `20` FPU records in `microload-74.ibin` (`[76..95]`, 10 Rev-1 + 10 Rev-2) load **TI `TMS34082`** instructions directly to Scratchpad `0x0000` (run in host-independent mode via `FPU-CONTROL<20>` and polled via `FPCN` `COINT`). Decoding the exact `TMS34082` instruction subset used by `[76..95]` is scoped to Phase 2 of [`../designs/framethrower-lle-design.md`](../designs/framethrower-lle-design.md).
3. **`DEBUG-MEMORY` (`+0x008403A0`), `DRAW-DATA-CONTROL`, `SHIFT-CONTROL`, `FILL-INVERSE` & `MAIN-CONTROL<19>` — `[RESOLVED]`**: All bitfields and trace-FIFO / interrupt semantics are now documented in §4.3 and §4.6.
4. **RAMDAC DMA `C0` / Bit-25 Wiring (`[RESOLVED]`) & `Bt462` Silicon ID (`0x200`, `TBD`)**: RAMDAC DMA `addr<25>` → `C0` polarity (`0x04000000`=`RAMDAC-CONTROL-2`, `0x06000000`=`RAMDAC-CONTROL-3`) is now empirically resolved via `PHOTON-MAIN:DMA-TO-RAMDACS` and `Bt461` Table 1 (§4.8). Only the exact readback byte of `Bt462` `RAMDAC-CONTROL.ID-REG` (`0x200`, unused during normal `INITIALIZE-RAMDAC`, diagnostic-only) remains `TBD`.

---

## 11. Related Documentation & Primary Sources

- [Full-Fidelity Symbolics FrameThrower (Photon Rev 2) Emulation](../designs/framethrower-lle-design.md) — Phase 1 strict 4-board ASQ LLE, ABI v6, COW rewind, and Phase 2 TI `TMS34082` FPU design.
- [Volume 4 — Merlin-II Motherboard Core, Timers, Interrupts & VMEbus Architecture](./04-merlin-ii-core-and-vmebus.md) — VIC068 VMEbus master/polled windows and interrupt masks.
- [FrameThrower Architecture & Pipelines](../framethrower-architecture-and-pipelines.md) — Concise architectural guide to Photon's three execution pipelines, `*MAIN-QUEUE*` protocol, and HLE/LLE emulation strategy.
- [Color Graphics Plan](../plans/color-graphics-plan.md) — Univision UDC-3400 architecture and Milestones 1–4 roadmap.
- [`tools/ivasm/`](../../tools/ivasm/) — Ivory `.ibin` disassembler/assembler used to inspect and verify all 16 FrameThrower `.ibin` drivers and `ifep/i328-framethrower.sync.~1~`.
- Primary Genera 8.3 sources (local, git-ignored):
  - `genera-original/sys.sct/color/framethrower/{probe,hardware-definitions,basic,photon-hardware,photon-operations,avp-hardware,avp-operations,command-queue,screen,bitmap,initialization,interface-routines,xl-io,xl-ops,xl-ui,video}.ibin*`
  - `genera-original/sys.sct/color/framethrower/microload-74.ibin.~1~`
  - `genera-original/sys.sct/color/framethrower/sync/{cadbuffer,ntsc,pal,hdtv,misc}.lisp*`
  - `genera-original/sys.sct/color/photon.lisp.~119~`
  - `genera-original/sys.sct/i-sys/console.lisp` (`framethrower-ccu-console`)
  - `genera-original/sys.sct/ifep/i328-framethrower.sync.~1~`
