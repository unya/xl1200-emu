# Symbolics FrameThrower (Photon + AVP) Execution Pipelines, Command Queues & Microcode

This guide summarizes the execution architecture, host-to-board command-queue protocol, microcode delivery format, and emulation strategy for the **Symbolics FrameThrower (Photon + AVP)** VMEbus color graphics and video subsystem.

Everything below derives from disassembling all 16 Genera 8.3 `.ibin` drivers in `genera-original/sys.sct/color/framethrower/` plus `ifep/i328-framethrower.sync.~1~` and `microload-74.ibin` using [`tools/ivasm/`](ivory-assembler.md). For complete register bitfields, ID PROM layouts, AVP register tables, and per-opcode packet schemas, see **[Volume 7 — VMEbus Color Graphics](hardware-reference/07-vme-color-graphics.md)**; for the C11 emulator roadmap, see [`docs/color-graphics-plan.md`](color-graphics-plan.md).

---

## 1. Hardware Execution Pipelines (Three Cooperating Engines per Photon Board)

A FrameThrower system connects **1–4 Photon boards** (`8 MB` VRAM each: 1 board = 8-bit unfolded or 32-bit `:FOLDED`; 4 boards = 32-bit R/G/B/A synchronized over the frontplane / baby backplane interboard bus) plus optional **AVP** video boards (`NTSC/PAL-AVP`, `601-AVP`, `UNIVERSAL-AVP`).

```mermaid
flowchart LR
    HOST["XL1200 Host (Merlin-II VMEbus A32D32, AM=0x09)"]

    subgraph PHOTON["Photon Board (8 MB VRAM, 1-4 boards)"]
        direction TB
        DP["1. Direct VME -> 8x Drawing Processors (DPs)<br/>DISPLAY-MEMORY-MODE-0..7, MODE-0 ALU/Masks<br/>Fill Windows (+0x80000 / +0x100000 / +0x180000)"]
        ASQ["2. Address Sequencer (ASQ)<br/>Weitek XL-8136 PSU + XL-8137 IPU + Photon ASQ ASIC<br/>56-bit Microcode (32b XL-8000 + 24b Bank 1), Opt XL-3132 FPU"]
        SPAD["Scratchpad SRAM (+0x00800000 / Broadcast +0x00700000)<br/>*MAIN-QUEUE* (0x2000..0x401B)<br/>*VERTICAL-QUEUE* (0x1800..0x1FFF)<br/>*BIT-QUEUE* (0x1000..0x17FF)"]
        VRAM["8 MB VRAM<br/>(Plane / Pixel / Component / Folded)"]
        VDP["3. Video Display Processor (VDP)<br/>2x L1A3707 VDP + 10-word BIT Scanout<br/>4x Brooktree Bt462KG135 RAMDACs + Bt438KC"]
    end

    HOST -->|"VRAM / MODE-0 Fill"| DP --> VRAM
    HOST -->|"BAR2 Block Write + Atomic Opcode"| SPAD
    SPAD <-->|"Ring Consumer / Sync"| ASQ
    ASQ <-->|"2D / 3D / Compositing"| VRAM
    SPAD -->|"BIT Descriptors"| VDP
    VRAM --> VDP --> OUT["RGB / Sync Output (or DVC -> AVP)"]
```

Each Photon board runs **three distinct hardware pipelines**:

### 1.1 Direct VMEbus → Drawing Processor (DP) Pixel Pipeline (`MODE-0..7` + 8× `L1A3686` DPs)
- Each Photon carries **8× `L1A3686 PHOTON DP` Drawing Processors** (`DP-CONFIGURATION.DPS-PER-BOARD = 8-DPS`), one per bitplane (`component * 8 + 0..7`).
- Eight VME address-translation segments (`DISPLAY-MEMORY-MODE-0..7` at `+0x00840200..207`, `#o41001000`) map host accesses into VRAM as `PLANE` (1-bit, `0x10B`), `2-BIT`, `4-BIT`, `8-BIT`, `16-BIT`, `PIXEL` (32-bit RGBA, `0x00B`), `COMPONENT` (`0x20B`), or `MODE-0` DP/Fill space (`FILL/DP-ACCESS = 1`).
- Four independent **DP process contexts (`0..3`)** hold:
  - `PLANE-MASK-0..3`
  - `DP-ALU-0..3` (8-bit 3-argument boolean truth table: `<3:0>` for mask=1, `<7:4>` for mask=0, plus bit `<13>` `FOLDED`)
  - `FILL-DATA-A-0..3` (foreground) and `FILL-DATA-B-0..3` (background)
  - `SOURCE-SHIFT-CONTROL` and `MASK-SHIFT-CONTROL` barrel shifters
- Writing 1-bit masks to the `MODE-0` hardware Fill windows (`FILL-EXPAND` `+0x80000`, `FILL-MASK` `+0x100000`, `FILL-INVERSE` `+0x180000`) expands 32 pixels per VME word directly through `DP-ALU` and `PLANE-MASK` — even when `remote-drawing-enabled = nil`.

### 1.2 Address Sequencer (ASQ) Microcoded Execution Pipeline
- Confirmed from Photon board photography (`PCBA 170857`, `S/N 388`, 1990) and Weitek XL-Series documentation, the **ASQ** combines a **Weitek `XL-8136` Program Sequencing Unit (PSU)**, a **Weitek `XL-8137` 32-bit Integer Processing Unit (IPU)**, and Symbolics' custom **`PHOTON ASQ` companion ASIC**, executing **56-bit horizontal microinstructions** from a 32 KW+ dual-bank store:
  - `MICROCODE-BANK-0` (`+0x00880000`): bits `<31:0>` — native **32-bit Weitek `XL-8136` + `XL-8137`** instruction word (long sequencer/transfer ops or 8-bit sequencer op + 24-bit IPU op).
  - `MICROCODE-BANK-1` (`+0x008C0000`): bits `<55:32>` (stored in `<23:0>`) — **24-bit Photon horizontal control word** (scratchpad read/write strobes `<19:18>`, Difference Engine `<17>`, DP Addr Gen `<16>`, Addr Gen `<21:20>`, Pixel Pipe `<15:7>`, DP command `<5:0>`).
- Controlled via `MAIN-CONTROL` (`+0x00840300`): `RUN <18>`, `ASQ-RESET <8>` (active-low; reset starts at PC `0`), `SINGLE-STEP <9>`, and `ASQ-COMMUNICATION` (`+0x0084020C`, 4-bit ASQ/Bus status nibbles).
- **Internal Microarchitecture** (confirmed across both board silicon and register/diagnostic opcodes `91..226` in `command-queue.ibin`):
  - **Weitek `XL-8137` 36×32 register file**: `R0..R31` + 4 shadow/banked registers (`R28P..R31P` swapped via `swbank`), plus `.psr`, `.adr`, `.am`, `.al`, `.flr`, `.sar`, context-saved in Scratchpad `*REGISTER-SAVE-RESTORE*` (`0x401C..0x403B`).
  - **Weitek `XL-8136` sequencer state**: 32-deep hardware call/loop stack, `.ssr`, `.tim`, `.iea`, `.ifa`, `.brk`, `.ibr`, `bsrstk` (`0x0A`) dynamic stack-call dispatch, and `brc` (`bf`/`bt`) / `endloop` (`endloop.f`/`endloop.t`) conditional polarity (`c=0` false, `c=1` true).
  - **Custom `PHOTON ASQ` external registers** (accessed via `XL-8136` external register transfers `extn`): **Difference Engine**, **Address Generator**, **DP Address Generator**, **Pixel Multiplier**, **Framegrabber counters**, and **Sync/Blank Timing**.
  - Optional **Weitek `XL-3132` (`WTL 3132`) FPU** (144-pin PGA socket, `FPU-CONTROL` `+0x008403C0`, scratch area `*FPU-SCRATCH*` `0x0000..0x0FFF`) for 3D transforms (`opcodes 270..271, 283..284, 287`).
- **Full Disassembly**: `tools/ivasm/bin/ivasm disasm-asq` decodes **100% (`153,198 / 153,198` words across all `344` records incl. `248` diagnostics, `0` unknown)** of `microload-74.ibin` (both Rev 1 `< 400` and Rev 2 `>= 400` builds) and `i328-framethrower.sync.~1~` (`418 / 418` words). See [Volume 7 §8.4](hardware-reference/07-vme-color-graphics.md#84-decoded-56-bit-asq-microinstruction-isa-weitek-xl-8136--xl-8137--photon-bank-1) for the full ISA breakdown and external register map.

### 1.3 Video Display Processor (`2× L1A3707` VDP) + Block Index Table (BIT) Scanout Pipeline
- Rather than a fixed single framebuffer origin, ASQ sync microcode walks a **circular linked list of 10-word `VIDEO-BLOCK` descriptors** in Scratchpad `*BIT-QUEUE*` (`0x1000..0x17FF`), headed by `*BIT-FRAME-POINTER*` (`0x403F`), reloading **2× `L1A3707` (`P/N 116220`) `PHOTON VDP`** ASICs per horizontal screen band.
- Each `VIDEO-BLOCK` reloads the VDP per horizontal screen band: `VIDEO-ADDRESS` (mode `<31:28>` + VRAM start), `VIDEO-ADDRESS-INCREMENT` (stride), `LINE-LENGTH`, `LINE-START`, `PAN`, `X-ZOOM`, `Y-ZOOM`, `MAP-MODE` (`VDP-CONTROL-2/3` — 8-bit / 24-bit folded / replacement & transparent overlays / stencil), `NUMBER-OF-LINES`, and `NEXT-BLOCK-ADDRESS`.
- Double-buffering (`WRITE-NEW-BIT`) allocates new blocks in the unused half of `*BIT-QUEUE*`, checks `*BIT-FRAME-POINTER*` for non-overlap, and atomically patches the old tail's `NEXT-BLOCK-ADDRESS` to switch tear-free at VSYNC.
- Output passes through **4 parallel Brooktree `Bt462KG135` 135 MHz 8-bit indirect RAMDACs** (`RAMDAC-CONTROL-0..3` at `+0x00840360..363` / `#o41001540..1543`, 1024-entry primary palette in 4×256 segments + 256-entry alternate + 32-entry overlay + `CR0..CR2` and read/blink masks), clocked by a **Brooktree `Bt438KC`** clock generator.

---

## 2. Command Execution Protocol (`*MAIN-QUEUE*` & `*VERTICAL-QUEUE*`)

All host-to-ASQ commands flow through lock-free single-producer/single-consumer ring buffers in **Scratchpad Memory** (`+0x00800000` local, or `+0x00700000` **Global Broadcast** when `MAIN-CONTROL.GLOBAL-ACCESS-ENA = 1`, feeding all 1–4 Photon boards simultaneously):

| Scratchpad Region | Word Range | Purpose |
| :--- | :--- | :--- |
| `*FPU-SCRATCH*` | `0x0000..0x0FFF` | Optional FPU daughterboard working area (`4,096` words) |
| `*BIT-QUEUE*` | `0x1000..0x17FF` | Double-buffered 10-word VDP `VIDEO-BLOCK` descriptors (`2,048` words) |
| `*VERTICAL-QUEUE*` | `0x1800..0x1FFF` | VSYNC-synchronized command ring (`2,048` words); consumer `*VERTICAL-FRAME-POINTER*` (`0x403E`) |
| `*MAIN-QUEUE*` | `0x2000..0x401B` | Asynchronous command ring (`8,220` words); consumer `*FRAME-POINTER*` (`0x403D`) |
| `*REGISTER-SAVE-RESTORE*` | `0x401C..0x403B` | ASQ context-save register block (`32` words) |
| Queue Control / Faults | `0x403C..0x405B` | `*RETURN-VALUE-POINTER*` (`0x403C`), `*FRAME-POINTER*` (`0x403D`), `*VERTICAL-FRAME-POINTER*` (`0x403E`), `*BIT-FRAME-POINTER*` (`0x403F`), `*ERROR-FLAG*` (`0x405A`: `1`=PC error, `2`=stack error), `*ERROR-PC*` (`0x405B`) |

### Lock-Free Handshake (`ALLOCATE-FRAME` → `PUSH-FRAME-SELF` → `ACTIVATE-FRAME`)

```mermaid
sequenceDiagram
    participant Host as XL1200 Host (Genera)
    participant Ring as Scratchpad *MAIN-QUEUE*
    participant ASQ as Photon ASQ Consumer (*FRAME-POINTER*)

    Note over Ring,ASQ: Idle: *FRAME-POINTER* == QFP, Ring[QFP] == *EXECUTE-WAIT (1)
    Host->>Ring: 1. Write args at [QFP+1 .. QFP+N-1] (Ivory BAR2 %BLOCK-WRITE)
    Host->>Ring: 2. Write trailing *EXECUTE-WAIT (1) at [QFP+N]
    Host->>Ring: 3. Atomically overwrite [QFP+0] with 32-bit opcode (SYS:WITHOUT-ABORTS)
    ASQ->>Ring: 4. Sees opcode != 1, dispatches entry table[opcode]
    ASQ->>Ring: 5. Advances *FRAME-POINTER* to QFP+N, parks on [QFP+N] == 1
```

1. **Idle state**: `*FRAME-POINTER* == QFP`, and `scratchpad[QFP]` holds **`*EXECUTE-WAIT` (`1`)** — the ASQ polls `[QFP]` without advancing.
2. **Ring wrap at `0x401B`**: Host writes `1` at `0x2000`, writes `0x2000` at `[QFP+1]`, and overwrites `[QFP+0]` with **`*EXECUTE-INDIRECT` (`2`)**, causing the ASQ to jump `*FRAME-POINTER*` back to `0x2000`.
3. **Command dispatch**: Host writes `N-1` argument words at `[QFP+1..QFP+N-1]` (via Ivory `BAR2` `%BLOCK-WRITE`), writes a new trailing **`*EXECUTE-WAIT` (`1`)** at **`[QFP+N]`**, and atomically (inside `SYS:WITHOUT-ABORTS`) overwrites **`[QFP+0]`** with the **32-bit opcode**.
4. **Inline data & return values**: Inline arrays (`PUSH-DATA-ARRAY`) are copied into the ring ahead of the sentinel; commands returning values reserve output slots at the end of the frame and spin until `*FRAME-POINTER* == QFP`.

---

## 3. Command Opcodes & Microcode Structure

### 3.1 Entry-Point Jump Table (`DEF-UCODE-EXTERNALS` in `command-queue.ibin`)
Microcode addresses **`0..511`** (`*max-ucode-entry-point* = 0x200`) form the **ASQ entry-point dispatch table**. A command opcode in `*MAIN-QUEUE*` is literally its microcode entry-point index (`0 = *RESET`, `1 = *EXECUTE-WAIT`, `2 = *EXECUTE-INDIRECT`, `3 = *SYNC-INTR-INIT`, ...).

Genera defines **289 entry points (`0..288`)** in `*UCODE-EXTERNALS*`:

| Opcode Range | Subsystem & Representative Operations |
| :--- | :--- |
| `0..8` | Executive, interboard bus tests (`4..6`), and VSYNC sync/wait (`3 = *SYNC-INTR-INIT`, `7 = *WAIT-FOR-VERTICAL-RISING-EDGE`, `8 = *WAIT-FOR-VERTICAL-ON`). |
| `9..20` | Core 2D Genera window ops (`DRAW-LINE-{UNFOLDED,FOLDED}`, `DRAW-RECTANGLE`, `DRAW-TRIANGLE`, `BITBLT`, `INTERBOARD-MOVE`, `BITBLT-CHAR*`, `BITBLT-STIPPLE*`, `DRAW-STRING*`). |
| `21..83` | Color LUTs, unpacking BITBLTs (`32↔8`), IHS↔RGB conversion, image filters (`DIFFUSE`/`EDGE-FINDER`/`EXPAND`/`SHRINK`), 2D transforms/rotate/scale, and S-Paint soft-matte compositing & dithering. |
| `84..90` | 3D geometry (`RECOMPUTE-NORMALS`, `DRAW-EDGES`, `DRAW-FACES`, `BACKFACE-SLOTS`) and framegrab abort/stop. |
| `91..226` | Internal ASQ engine register read/write (`91..219`) and hardware self-tests / interboard diagnostics (`220..226`). |
| `227..250` | Shading (`SHADE-*`), `START-FRAMEGRAB` (`230`), Z-buffered 3D (`233`), and 4-board/unfolded filter, dither, scatter & mosaic variants. |
| `251..267` | Circles (`251..254`: `DRAW-CIRCLE{-OUTLINE,}-{FOLDED,UNFOLDED}`) and additive 2D drawing ops (`255..267`: `ADD-{TRIANGLE,RECTANGLE,LINE,CHAR,STIPPLE,STRING,BITBLT}*`). |
| `268..288` | `DRAW-RECTANGLE-4-BOARD-PACKED` (`268`), Z-buffered 4-board (`269`), FPU transforms (`270..271, 283..284, 287`), `ADD-CIRCLE*` (`275..278`), `UNPACK-24` (`279..280`), Coyne's transforms (`281..284`), `RLD/RLE-4-BOARDS` (`285..286`), and `FAST-TRANSFORM*` (`287..288`). |

> [!IMPORTANT]
> **Critical Boot Handshake Gotcha**: `START-SYNC` enqueues 2-word `*SYNC-INTR-INIT` (opcode `3`) with the sync program's `:MICROCODE-ADDRESS` (`0x8000xxxx` logical / `0x7C00..0x7FFF` physical), and `ENSURE-SYNC-VIDEO-CLOCKS` immediately spins polling **`VIDEO-CONFIGURATION` (`+0x00840380`) bit 14 (`SOFT-SPARE`, mask `0x4000`) until the sync microcode clears it to `0`**.

### 3.2 Microcode Delivery (`microload-74.ibin` & `i328-framethrower.sync.~1~`)
Both files are standard **Genera Ivory FASL v5 data containers** containing zero compiled Lisp functions (`tools/ivasm/bin/ivasm inspect` auto-detects both by `#xF013` magic):

- **`microload-74.ibin`** (`1.87 MB`, `344` records):
  - `62` Photon sync programs
  - `8` NTSC/PAL-AVP sync programs
  - `4` Universal-AVP sync programs
  - `2` `Photon-Main-Microcode` builds (Rev 1 & Rev 2, v85)
  - `20` `Photon-FPU-Microcode` builds
  - `248` hardware diagnostics
  - Loaded by `INTERPRET-MICROLOAD-RECORDS` (`xl-io.ibin`) using **8 loader bytecodes (`0..7`)**:
    - `0`: Block VME write (e.g., to `0x8xxxx` Bank 0 and `0xCxxxx` Bank 1)
    - `1` / `2`: Read-modify-write OR / AND
    - `3`: Incrementing fill
    - `4`: Serial bit-bang
    - `5`: IFEP metadata
    - `6` / `7`: Symbol / address table tags (binding `:MICROCODE-ADDRESS` properties such as `0x7C00` / logical `0x80007C00`)
- **`i328-framethrower.sync.~1~`** (`4,990 B`, IFEP cold-boot sync profile for Sony `1280×1024` CADBuffer):
  - Loads dual-bank sync microcode at `0x0000` (`358` words) and `0x7F84` (`60` words).
  - Writes `#x800000CE` at `*MAIN-QUEUE*` (`0x2000`).
  - Writes a 10-word `VIDEO-BLOCK` descriptor at `*BIT-QUEUE*` (`0x1000`).
  - Programs the HSYNC PLL (`63.657 kHz`, `/1`, EEPOTs `27`/`20`).

---

## 4. C11 Emulation Architecture & Status (`emu/src/vme_framethrower.c`)

Although the **56-bit ASQ ISA (`Weitek XL-8136` + `XL-8137` + Photon Bank 1)** is 100% disassembled in [`tools/ivasm/`](ivory-assembler.md) (`ivasm disasm-asq`), **Command-Queue HLE** is the cleanest and fastest C11 emulation architecture — **implemented and live-verified across Milestones 4a–4c** in `emu/src/vme_framethrower.c` with configurable **4-board** (`:FOUR-BOARD`, 4 × 8 MiB = 32 MiB unified RGBA VRAM, default for secondary `--color framethrower`) and **1-board** (`:SINGLE-BOARD`, 8 MiB VRAM, default for `--color-primary` CCU console) Photon Rev 2 topologies (`--framethrower-boards <auto|1|4>`, `.scm` `:framethrower-boards`, Machine Setup UI toggle), per-board 32 KW Scratchpads and 2×32 KW microcode banks, global broadcast (`+0x00700000`), and **41 `*MAIN-QUEUE*` HLE opcodes** (including `14` `INTERBOARD-MOVE` and ASQ-verified `BITBLT`/`DRAW-TRIANGLE`/`DRAW-CIRCLE` handling; tracked in [`docs/color-graphics-plan.md`](color-graphics-plan.md#6-phase-4-symbolics-framethrower-photon--avp)):

| Milestone | Status | VME A32 Base & Target Mode | Implemented Hardware / Queue Emulation |
| :--- | :---: | :--- | :--- |
| **4a — Cold-Load Console** | **`[DONE]`** | **`0x00000000`** (system `0`, `--color-primary`) — `framethrower-ccu-console` (1-bit IFEP & Genera primary console) | **Zero ASQ/queue logic**: `ID-PROM` (`PN 0x00029B69`, `SN = 1200` Rev 2), `DISPLAY-MEMORY-MODE-0` (`0x10B`), `RAMDAC-CONTROL-0..3`, Segment-0 bitplane-0 VRAM, and dual-bank microcode/scratchpad RAM backing. Matches stock `i-sys/console.lisp` hardcoded `#o41001000` / `#o41001540` offsets. |
| **4b — Direct Color System** | **`[DONE]`** | **`0x20000000`** (system `8`, dual-head default auto-selecting **4-board `:FOUR-BOARD`** 32 MiB; disjoint from `IVPV` `0xFE000000`, `IVFB` `0xF8000000`, Univision `0x90000000`) or **`0x00000000`** (`--color-primary` CCU auto-selecting **1-board `:SINGLE-BOARD`** 8 MiB) — `remote-drawing-enabled = nil` (8-bit unfolded & 32-bit folded/RGBA) | **Executive/sync & interboard ASQ stub** (`1` `*EXECUTE-WAIT`, `2` `*EXECUTE-INDIRECT`, `3` `*SYNC-INTR-INIT` clearing `VIDEO-CONFIGURATION.SOFT-SPARE`, `4..6` P3 `*INTERBOARD-TEST*` for `CHECK-INTERBOARD-BUS`, `7` `*WAIT-FOR-VERTICAL-RISING-EDGE`, `8` `*WAIT-FOR-VERTICAL-ON`) + 10-word BIT `VIDEO-BLOCK` scanout + `MODE-0` DP/Fill windows + global broadcast (`+0x00700000`). |
| **4c — Accelerated Drawing** | **`[DONE]`** | **`0x20000000`** (or `0x00000000` with `--color-primary`) — `remote-drawing-enabled = t` | **41-opcode `*MAIN-QUEUE*` Command-Queue HLE**: intercepts exec/sync (`1..8`), core 2D (`9..20`, including 11-word `14` `INTERBOARD-MOVE` and Photon ASQ-verified `BITBLT`/`DRAW-TRIANGLE`), circles (`251..254`), additive 2D (`255..267`), and additive circles (`275..278`) directly in C on Photon VRAM (1-board and 4-board) and advances `*FRAME-POINTER*`, avoiding 56-bit ASQ microcode LLE overhead. Verified against live Genera 8.3 color demos via [`scripts/test-framethrower-color-demos.py`](../scripts/test-framethrower-color-demos.py). |
