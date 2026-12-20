# Symbolics FrameThrower (Photon + AVP) Execution Pipelines, Command Queues & Microcode

This guide summarizes the execution architecture, host-to-board command-queue protocol, microcode delivery format, and emulation strategy for the **Symbolics FrameThrower (Photon + AVP)** VMEbus color graphics and video subsystem.

Everything below derives from disassembling all 16 Genera 8.3 `.ibin` drivers in `genera-original/sys.sct/color/framethrower/` plus `ifep/i328-framethrower.sync.~1~` and `microload-74.ibin` using [`tools/ivasm/`](ivory-assembler.md), together with the primary Photon (internal codename **Iguana**) hardware architecture specifications. For complete register bitfields, ID PROM layouts, AVP register tables, and per-opcode packet schemas, see **[Volume 7 — VMEbus Color Graphics](hardware-reference/07-vme-color-graphics.md)**; for shipped Milestones 4a–4c see [`docs/plans/color-graphics-plan.md`](plans/color-graphics-plan.md), and for the proposed strict 4-board ASQ LLE & optional TI `TMS34082` FPU design see [`docs/designs/framethrower-lle-design.md`](designs/framethrower-lle-design.md).

---

## 1. Hardware Execution Pipelines (Three Cooperating Engines per Photon Board)

A FrameThrower (internal codename **Iguana**) system connects **1–4 Photon boards** (`8 MB` VRAM and `32 KW` Scratchpad SRAM each, `12 MHz` production ASQ clock: 1 board = 8-bit unfolded `4K×2K` or 32-bit `:FOLDED` `2K×1K`; 4 boards = 32-bit `4K×2K` R/G/B/A synchronized over the P3 interboard bus) plus optional **AVP** video boards (`NTSC/PAL-AVP`, `601-AVP`, `UNIVERSAL-AVP`). The VMEbus interface is **slave-only A32/D32 with BLT and read-ahead** (no VME master DMA), responding to all 6 A32 Address Modifiers (`AM = 0x09..0x0B, 0x0D..0x0F`) over a dynamic `16..128 MW` (`64..512 MiB`) aperture (`MAIN-CONTROL.SYSTEM-SIZE<7:5>`).

```mermaid
flowchart LR
    HOST["XL1200 Host (Merlin-II VMEbus A32D32+BLT Slave, AM=0x09..0x0F)"]

    subgraph PHOTON["Photon / Iguana Board (8 MB VRAM, 1-4 boards)"]
        direction TB
        DP["1. Direct VME -> 8x Drawing Processors (DPs)\nDISPLAY-MEMORY-MODE-0..7, Proc 0-1 Masks/Fill (no VME RMW)\nFill Windows (+0x80000 / +0x100000 / +0x180000)"]
        ASQ["2. Address Sequencer (ASQ, 12 MHz)\nWeitek XL-8136 PSU + XL-8137 IPU + Photon ASQ ASIC\n56-bit Microcode (32b XL-8000 + 24b Bank 1), Opt TI TMS34082 FPU"]
        SPAD["32 KW Scratchpad SRAM (+0x00800000 / Global +0x00700000)\n*FPU-SCRATCH* (TMS34082 code+data), *BIT-QUEUE*,\n*VERTICAL-QUEUE*, *MAIN-QUEUE*"]
        VRAM["8 MB VRAM\n(Plane / Packed / Pixel / Component / Strip / Folded)"]
        VDP["3. Video Display Processor (VDP)\n2x L1A3707 VDP + Per-Scanline Sync EXT1 / BIT Scanout\n4x Brooktree Bt462KG135 (Bt461-compat) RAMDACs + Bt438KC"]
    end

    HOST -->|"VRAM / MODE-0 Fill"| DP --> VRAM
    HOST -->|"BAR2 Block Write + Atomic Opcode"| SPAD
    SPAD <-->|"Ring Consumer / Sync"| ASQ
    ASQ <-->|"2D / 3D / Compositing (Proc 2-3 RMW)"| VRAM
    SPAD -->|"VDP/RAMDAC DMA & BIT"| VDP
    VRAM --> VDP --> OUT["RGB / Sync Output (or DVC -> AVP)"]
```

Each Photon board runs **three distinct hardware pipelines**:

### 1.1 Direct VMEbus → Drawing Processor (DP) Pixel Pipeline (`MODE-0..7` + 8× `L1A3686` DPs)
- Each Photon carries **8× `L1A3686 PHOTON DP` Drawing Processors** (`DP-CONFIGURATION`: `<4:0>` `BITPLANE`, `<5>` `REGISTER-READ-ENA`, `<10:6>` one-hot `DPS-PER-BOARD` = `0x100` for `8-DPS`, `<12:11>` `DP-REV`, `<31:24>` `WRITE-ENABLES<7:0>` writable only while `MAIN-CONTROL.DP-ENABLE<0> = 0`), one per bitplane (`component * 8 + 0..7`).
- Eight VME address-translation segments (`DISPLAY-MEMORY-MODE-0..7` at `+0x00840200..207`, `#o41001000`) map host accesses into VRAM as `PLANE` (1-bit, `0x10B`), `2-BIT`, `4-BIT`, `8-BIT`, `16-BIT`, `PIXEL` (32-bit RGBA, `0x104`), `8/16-BIT COMPONENT` (`0x106`/`0x107`, replicating one byte 4× or halfword 2×), or `MODE-0` DP/Fill space (`FILL/DP-ACCESS = 1`, occupying the low `2 MW` `0x000000..0x1FFFFF`; `0x200000..0x6FFFFF` is unused). ASQ memory accesses also support **Strip Mode** (`mode 5`).
- Four independent **DP process contexts (`0..3`)** — **Processes `0..1` for VMEbus** (`DP-ALU<12:8>` hardwired `0`) and **Processes `2..3` for ASQ & framegrabber** — hold:
  - `PLANE-MASK-0..3`
  - `DP-ALU-0..3` (8-bit 3-argument boolean truth table `<7:0>`, ASQ/FG source/mask/dest routing `<12:8>`, and `<13>` `FOLDED`)
  - `FILL-DATA-A-0..3` (foreground) and `FILL-DATA-B-0..3` (background)
  - 12 component-addressed **Draw-Data** (`+24..29`) and **Draw-Data-Increment** (`+16..21`) registers (8-bit components `0..3`, 16-bit components `0/1` and `2/3`), `DRAW-DATA-CONTROL` (`+23`), 3× `32×8` Source/Mask/Dest RAM/FIFOs, and `SOURCE-SHIFT-CONTROL` / `MASK-SHIFT-CONTROL` (`+30..31`) 64→32 barrel shifters
- **No VMEbus-initiated RMW & Fill-Mode Semantics**: Photon board hardware does **not** support VMEbus-initiated read-modify-write (RMW) boolean ALU cycles (`DP-ALU<7:0>` must be `0x55` `SETA` for VME processes `0..1`; full 3-argument DP boolean RMW runs under ASQ control in processes `2..3`). Writing 1-bit masks to the `MODE-0` Fill windows (`FILL-EXPAND` `+0x80000`, `FILL-MASK` `+0x100000`, `FILL-INVERSE` `+0x180000`) expands 32 pixels per VME word using `PLANE-MASK` and Fill write-enables (`FILL-MASK`: `1`→`FILL-DATA-A`, reads `0x00000000`; `FILL-INVERSE`: `0`→`FILL-DATA-A`, reads `0xFFFFFFFF`; `FILL-EXPAND`: `1`→`A` / `0`→`B`, reads `0x00000000`). In **1-board folded mode**, each DP holds 4 logical plane-mask bits (stride-4 across physical pixels), and folded Fill writes consume only **8 bits per cycle** (selected by `addr<1:0>`, updating 8 logical 32-bit pixels = 32 physical bytes per write, requiring 4 consecutive writes for 32 logical pixels).
- **Multi-board read ownership**: Global device space (`+0x007xxxxx`) broadcasts writes to all `GLOBAL-ACCESS-ENA=1` boards and performs **byte-lane-sliced Global Reads** (each board with `GLOBAL-ACCESS-ENA=1` and `GLOBAL-READ-ENA=1` drives only its `COMPONENT<4:3>` byte lane), whereas MODE-0 full-copy DP register reads are driven onto VMEbus by the board with `MAIN-CONTROL.COMPONENT<4:3> = 0` (internally by the DP with `REGISTER-READ-ENA<5> = 1`).

### 1.2 Address Sequencer (ASQ) Microcoded Execution Pipeline
- Confirmed from Photon board photography (`PCBA 170857`, `S/N 388`, 1990), primary Photon/Iguana hardware specifications, and Weitek XL-Series documentation, the **ASQ** runs at **12 MHz (`83 ns`)** in production (10 MHz prototype, 12.5 MHz design goal) and combines a **Weitek `XL-8136` Program Sequencing Unit (PSU)**, a **Weitek `XL-8137` 32-bit Integer Processing Unit (IPU)**, and Symbolics' custom **`PHOTON ASQ` companion ASIC**, executing **56-bit horizontal microinstructions** from a live-accessible `32 KW` dual-bank SRAM (VMEbus R/W while running steals 2 cycles via `STALL`; ASQ can also write its own microcode with 2 wait states):
  - `MICROCODE-BANK-0` (`+0x00880000`): bits `<31:0>` — native **32-bit Weitek `XL-8136` + `XL-8137`** instruction word (long sequencer/transfer ops or 8-bit sequencer op + 24-bit IPU op). `cop` (`uCBUS<23:21>=111, <10>=0`) does not drive a Weitek coprocessor; instead `uCBUS<20:19>` muxes 4 hardware signals onto `XL-8136 FPCN` (`0`=Interboard Src Ready, `1`=Interboard Dst Ready, `2`=Diff Eng Sign, `3`=FPU `COINT`).
  - `MICROCODE-BANK-1` (`+0x008C0000`): bits `<55:32>` (stored in `<23:0>`) — **24-bit Photon horizontal control word**:
    - `<5:0>` `uMEM/DP<5:0>` (4-group display memory & DP control: Misc, Explicit-RAS, CAS-read, CAS-write; overridden as 5-bit AD Bus write address `0o100 | <4:0>` when `<23>=1`)
    - `<6>` `uNO-PREEMPT` (inhibits external IRQs, elevates arbiter priority, overrides `MAIN-CONTROL.RUN=0` and `SINGLE-STEP`; max 4 consecutive cycles)
    - `<13:7>` `uPIXEL-PATH<6:0>` (8-bit Multiplier Input Bus source mux, DP external mask clock, Interboard Data Bus write, and Multiplier FG/BG/Matte destination)
    - `<15:14>` `uPIXEL-PIPE<1:0>` (advance popped DP RAM/FIFO data into pixel path)
    - `<16>` `uDP-ADDR-GEN`, `<17>` `uDIFF-ENG` (also clocks DP Draw Data Increment when `DRAW-DATA-INC-ENA=1`)
    - `<20:18>` `uMISC<2:0>` (3-bit enum: `0`=nop, `1`=Local Dev Write, `2`=Local Dev Read, `3`=Sync Ack, `4`=Bus IRQ Ack, `5`=VDRAM DSF split shift-reg, `6`=Soft-Matte-to-D-Bus, `7`=Framegrabber Ack)
    - `<21>` `uADDR-GEN` (1-bit Memory Address Generator enable), `<22>` spare, `<23>` `uALT-AD-BUS-ADDR` (single-cycle AD Bus register write)
- Controlled via `MAIN-CONTROL` (`+0x00840300`): `RUN <18>`, `ASQ-RESET <8>` (active-low; resets PC to `0` without halting), `SINGLE-STEP <9>` (auto-clears `RUN` after 1 instruction unless `uNO-PREEMPT` is asserted), `INTERRUPT <19>` (host→ASQ level-triggered `EXT4` interrupt cleared by `uMISC=4`), and `ASQ-COMMUNICATION` (`+0x0084020C`, `<3:0>` ASQ→host RO, `<7:4>` host→ASQ R/W).
- **Internal Microarchitecture** (confirmed across board silicon, hardware specs, and register/diagnostic opcodes `91..226` in `command-queue.ibin`):
  - **Weitek `XL-8137` 36×32 register file**: `R0..R31` + 4 shadow/banked registers (`R28P..R31P` swapped via `swbank`), plus `.psr`, `.adr`, `.am`, `.al`, `.flr`, `.sar`, context-saved in Scratchpad `*REGISTER-SAVE-RESTORE*` (`0x401C..0x403B`).
  - **Weitek `XL-8136` sequencer state & dual Read FIFOs**: 32-deep hardware call/loop stack, `.ssr`, `.tim`, `.iea`, `.ifa`, `.brk`, `.ibr`, `bsrstk` (`0x0A`) dynamic stack-call dispatch, `brc`/`endloop` conditional polarity (`c=0` false, `c=1` true), and **two independent 3-word Read Data Path FIFOs** indexed by `CA<31>` (`ASQ INTR LEVEL`, separating base code from ISRs; +3 cycles fast / +4 cycles slow local reads).
  - **Custom `PHOTON ASQ` external registers** (accessed via `XL-8136` `extn` or `uALT-AD-BUS-ADDR`): **Difference Engine**, **Address Generator**, **DP Address Generator**, **Pixel Multiplier** (with exact `/254` sign-aware `pix-mult-prod-fudged` rounding), **Framegrabber counters** (`EXT2`/`uMISC=7`), **Sync/Blank Timing** (`EXT1`/`uMISC=3`), **Bus Communication**, and **Refresh Count Reset** (`#o137`).
  - **Optional TI `TMS34082` FPU** (144-pin PGA socket): 64-bit floating-point graphics processor running in **host-independent mode** directly out of shared **32 KW Scratchpad SRAM** starting at `0x0000` (`*FPU-SCRATCH*`), controlled by `FPU-CONTROL.FPU-RESET<20>` (`+0x008403C0`; `1`=reset/halt, `0`=run), polled by ASQ via `FPCN` `COINT` (`cop #xF80000`), and probed by `CHECK-FOR-FPU` executing a short Scratchpad program — used for 3D transforms (`opcodes 270..271, 283..284, 287`).
- **Full Disassembly**: `tools/ivasm/bin/ivasm disasm-asq` decodes **100% (`153,198 / 153,198` words across all `344` records incl. `248` diagnostics, `0` unknown)** of `microload-74.ibin` (both Rev 1 `< 400` and Rev 2 `>= 400` builds) and `i328-framethrower.sync.~1~` (`418 / 418` words). See [Volume 7 §8.4](hardware-reference/07-vme-color-graphics.md#84-decoded-56-bit-asq-microinstruction-isa-weitek-xl-8136--xl-8137--photon-bank-1) for the full ISA breakdown and external register map.

### 1.3 Video Display Processor (`2× L1A3707` VDP) + Per-Scanline Sync & BIT Scanout Pipeline
- Rather than scanning out a fixed origin, the ASQ Sync Engine fires **`EXT1` every horizontal scanline** (and 2×/line during 2H vertical pulses), cleared by `uMISC=3` (`Sync Ack`). On each scanline, ASQ sync microcode executes the VDRAM shift-register transfer (3-cycle standard or 4-cycle split transfer via `uMISC=5`), walks a software **circular linked list of 10-word `VIDEO-BLOCK` descriptors** in Scratchpad `*BIT-QUEUE*` (`0x1000..0x17FF`, headed by `*BIT-FRAME-POINTER*` `0x403F`), and reloads **2× `L1A3707` (`P/N 116220`) `PHOTON VDP`** ASICs and RAMDACs via ASQ-only **VDP DMA (`#o200000000`)** and **RAMDAC DMA (`#o400000000` / `#o600000000`)** local device spaces.
- Each `VIDEO-BLOCK` reloads the VDP per horizontal screen band: `VIDEO-ADDRESS` (mode `<31:28>` + VRAM start), `VIDEO-ADDRESS-INCREMENT` (stride), `LINE-LENGTH` (10-bit), `LINE-START` (10-bit), `PAN`, `X-ZOOM`, `Y-ZOOM`, `MAP-MODE` (`VDP-CONTROL-2/3` — 8-bit / 24-bit folded / replacement & transparent overlays / stencil), `NUMBER-OF-LINES`, and `NEXT-BLOCK-ADDRESS`.
- Double-buffering (`WRITE-NEW-BIT`) allocates new blocks in the unused half of `*BIT-QUEUE*`, checks `*BIT-FRAME-POINTER*` for non-overlap, and atomically patches the old tail's `NEXT-BLOCK-ADDRESS` to switch tear-free at VSYNC.
- Output passes through **4 parallel Brooktree `Bt462KG135`** (`Bt461`-compatible, 135 MHz 8-bit indirect) RAMDACs (`RAMDAC-CONTROL-0..3` at `+0x00840360..363` / `#o41001540..1543`, 1024-entry primary palette in 4×256 segments + 256-entry alternate + 32-entry overlay + `CR0..CR2` and read/blink masks; multi-board systems use only the Red RAMDAC on each board), clocked by a **Brooktree `Bt438KC`** clock generator.

---

## 2. Command Execution Protocol (`*MAIN-QUEUE*` & `*VERTICAL-QUEUE*`)

All host-to-ASQ commands flow through lock-free single-producer/single-consumer ring buffers in **32 KW Scratchpad Memory** (`+0x00800000` local, or `+0x00700000` **Global Broadcast** when `MAIN-CONTROL.GLOBAL-ACCESS-ENA = 1`, fanning out writes to all 1–4 Photon boards simultaneously while Global reads return byte-lane-sliced data per `MAIN-CONTROL.COMPONENT<4:3>` when `GLOBAL-READ-ENA = 1`):

| Scratchpad Region | Word Range | Purpose |
| :--- | :--- | :--- |
| `*FPU-SCRATCH*` | `0x0000..0x0FFF` | Optional TI `TMS34082` FPU program + data working area (`4,096` words) |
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

## 4. C11 Emulation Architecture & Roadmap (`emu/src/ft/vme_framethrower.c` → ASQ LLE)

Milestones **4a–4c** are **implemented and live-verified** in `emu/src/ft/vme_framethrower.c` (Core ABI v5), providing configurable **4-board** (`:FOUR-BOARD`, 32 MiB VRAM, default for secondary `--color framethrower`) and **1-board** (`:SINGLE-BOARD`, 8 MiB VRAM, default for `--color-primary` CCU console) Photon Rev 2 topologies (`--framethrower-boards <auto|1|4>`, `.scm` `:framethrower-boards`, Machine Setup UI toggle), per-board 32 KW Scratchpads and 2×32 KW microcode banks, global broadcast (`+0x00700000`), and **41 `*MAIN-QUEUE*` Command-Queue HLE opcodes** (tracked in [`docs/plans/color-graphics-plan.md`](plans/color-graphics-plan.md#6-phase-4-symbolics-framethrower-photon--avp)).

To unlock the remaining 248 official `*MAIN-QUEUE*` opcodes (S-Paint soft-matte compositing, filters, 3D/Z-buffer, RLE/RLD, and 136 internal ASQ register/diagnostic ops), all 248 `PHOTON-DIAGNOSTICS:*` self-tests, and hardware-transferable custom microcode, **Milestone 4d** ([`docs/designs/framethrower-lle-design.md`](designs/framethrower-lle-design.md), Core ABI v6) adopts an **LLE-first architecture** in two phases:
- **Phase 1 — Strict 4-Board ASQ LLE**: Emulate independent per-board `XL-8136` + `XL-8137` + `PHOTON ASQ` ASIC + 8× `L1A3686` DPs + P3 interboard FIFOs + per-scanline sync `EXT1` interrupts over hardware-true per-board planar VRAM, with `VFT0` v3 snapshots and `IvoryCheckpoint` (`Ctrl+F5`) COW rewind. The shipped 41-opcode HLE remains the default path under `--framethrower-mode auto` when unmodified stock microcode is loaded, automatically switching to pure LLE (`--framethrower-mode lle`) on modified or custom microcode (with `--framethrower-strict` hardware-hazard checking).
- **Phase 2 — Optional TI `TMS34082` FPU**: Add opt-in (`--framethrower-fpu`, off by default) host-independent `TMS34082` Scratchpad execution for `microload-74.ibin` `[76..95]` and FPU-accelerated 3D transforms.

| Milestone | Status | VME A32 Base & Target Mode | Hardware / Queue / LLE Emulation Scope |
| :--- | :---: | :--- | :--- |
| **4a — Cold-Load Console** | **`[DONE]`** | **`0x00000000`** (system `0`, `--color-primary`) — `framethrower-ccu-console` (1-bit IFEP & Genera primary console) | **Zero ASQ/queue logic**: `ID-PROM` (`PN 0x00029B69`, `SN = 1200` Rev 2), `DISPLAY-MEMORY-MODE-0` (`0x10B`), `RAMDAC-CONTROL-0..3`, Segment-0 bitplane-0 VRAM, and dual-bank microcode/scratchpad RAM backing. Matches stock `i-sys/console.lisp` hardcoded `#o41001000` / `#o41001540` offsets. |
| **4b — Direct Color System** | **`[DONE]`** | **`0x20000000`** (system `8`, dual-head default auto-selecting **4-board `:FOUR-BOARD`** 32 MiB; disjoint from `IVPV` `0xFE000000`, `IVFB` `0xF8000000`, Univision `0x90000000`) or **`0x00000000`** (`--color-primary` CCU auto-selecting **1-board `:SINGLE-BOARD`** 8 MiB) — `remote-drawing-enabled = nil` (8-bit unfolded & 32-bit folded/RGBA) | **Executive/sync & interboard ASQ stub** (`1` `*EXECUTE-WAIT`, `2` `*EXECUTE-INDIRECT`, `3` `*SYNC-INTR-INIT` clearing `VIDEO-CONFIGURATION.SOFT-SPARE`, `4..6` P3 `*INTERBOARD-TEST*` for `CHECK-INTERBOARD-BUS`, `7` `*WAIT-FOR-VERTICAL-RISING-EDGE`, `8` `*WAIT-FOR-VERTICAL-ON`) + 10-word BIT `VIDEO-BLOCK` scanout + `MODE-0` DP/Fill windows + global broadcast (`+0x00700000`). |
| **4c — Command-Queue HLE** | **`[DONE]`** | **`0x20000000`** (or `0x00000000` with `--color-primary`) — `remote-drawing-enabled = t` | **41-opcode `*MAIN-QUEUE*` Command-Queue HLE**: accelerates exec/sync (`1..8`), core 2D (`9..20`, including 11-word `14` `INTERBOARD-MOVE` and ASQ-verified `BITBLT`/`DRAW-TRIANGLE`), circles (`251..254`), additive 2D (`255..267`), and additive circles (`275..278`) natively in C (retained as `--framethrower-mode auto` stock default). Verified against live Genera 8.3 color demos via [`scripts/test-framethrower-color-demos.py`](../scripts/test-framethrower-color-demos.py). |
| **4d — Strict 4-Board ASQ LLE & Optional `TMS34082` FPU** | **`[PROPOSED]`** | Same VME bases (`--framethrower-mode auto\|hle\|lle`, `--framethrower-strict`, Phase 2 `--framethrower-fpu`) | **Full 56-bit ASQ LLE** (`XL-8136` + `XL-8137` + `PHOTON ASQ` ASIC + per-board 8× `L1A3686` DPs + planar 8 MiB/board VRAM + P3 FIFOs + per-scanline sync `EXT1`, all 289 stock opcodes, 248 diagnostics, custom microcode), Core ABI v6 (`VmeDeviceOps.peek`/`.on_rebind`), `VFT0` v3 snapshots, `IvoryCheckpoint` COW rewind, and Phase 2 opt-in **TI `TMS34082`** FPU. See [`docs/designs/framethrower-lle-design.md`](designs/framethrower-lle-design.md). |

---

## Progressive `1920×1080p` and `1920×1200p` Sync Programs

[`lisp/xl1200-emu/framethrower-hd-sync.lisp`](../lisp/xl1200-emu/framethrower-hd-sync.lisp) defines physical-hardware-safe progressive `1920×1080p` and `1920×1200p` sync programs for Genera (`FT:DEFINE-SYNC-PROGRAM`, `COLOR:DEF-SYNC-PROGRAM`, and runtime 56-bit ASQ sync microcode synthesis into `FT::*MICROLOAD-CACHE*`):

| Format | Resolution & Refresh | Timing (`H_tot × V_tot`) | Pixel Clock (`16 MHz / N`) | H-Blank (`µs` / 12 MHz ASQ cyc) | Hardware Compatibility |
|---|---|---|---:|---:|---|
| `:1080p` | `1920×1080p @ 60 Hz` (CEA-861) | `2200 × 1125` | `148.50 MHz` (`N=237`, `60.01 Hz`) | `280 px` / `1.89 µs` / `22.6 cyc` | 4-board 32 bpp / 1-board 8 bpp (`170 MHz` Bt461 RAMDAC) |
| `:1080p50` | `1920×1080p @ 50 Hz` | `2120 × 1125` | `119.25 MHz` (`N=284`, `50.08 Hz`) | `200 px` / `1.68 µs` / `20.1 cyc` | `135 MHz` Bt461 RAMDAC & 1-board 32 bpp folded (`≤ 120 MHz`, `2.07M ≤ 2.10M` px) |
| `:1200p` (`:1200p55`) | `1920×1200p @ 55 Hz` | `2200 × 1235` | `149.44 MHz` (`N=236`, `54.90 Hz`) | `280 px` / `1.87 µs` / `22.5 cyc` | 4-board 32 bpp / 1-board 8 bpp (`170 MHz` Bt461 RAMDAC) |
| `:1200p50` | `1920×1200p @ 50 Hz` | `2120 × 1235` | `130.91 MHz` (`N=259`, `50.02 Hz`) | `200 px` / `1.53 µs` / `18.3 cyc` | 4-board 32 bpp / 1-board 8 bpp (`135 MHz` Bt461 RAMDAC) |

**Why standard `1920×1200p @ 60 Hz` modes are omitted:**
- **Standard CVT `1920×1200p60`** (`193.62 MHz`) exceeds the Photon VCO ceiling (`160 MHz`), pixel data path ceiling (`155 MHz`), and `FT::GET-CLOCK-DIVISOR` (`> 160 MHz`).
- **CVT-RB v1 `1920×1200p60`** (`154.13 MHz`, `160 px` H-blank = `1.038 µs` = `12.5` ASQ cycles) is shorter than a worst-case split VDRAM shift-register transfer (`~16` cycles = `1.33 µs` @ 12 MHz); **CVT-RB v2** (`80 px` = `0.540 µs`) cannot even complete a normal shift-register load.
- **1-board 32 bpp folded mode** (`2048×1024` VRAM, `120 MHz` analog cap) cannot hold `1920×1200` (`2.30M > 2.10M` px) and supports `1920×1080p` only at `≤ 50 Hz` (`:1080p50`).

Because synthesized sync microcode has a novel hash outside stock ROM records, `--framethrower-mode auto` automatically latches into ASQ LLE when any of these modes is selected.
