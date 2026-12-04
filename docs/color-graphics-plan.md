# Color Graphics Implementation Plan: VMEbus, Univision UDC-3400 & Symbolics FrameThrower

> **Status: Future / Proposed Design Plan (Tier 2)** — Not yet implemented. Depends on the shared Merlin-II VMEbus & VIC068 bridge in [`docs/vme-bus-plan.md`](vme-bus-plan.md). See [`docs/ROADMAP.md`](ROADMAP.md) for overall sequencing and [`docs/emulator/README.md`](emulator/README.md) / [`docs/emulator/peripherals-and-backends.md`](emulator/peripherals-and-backends.md) for the currently implemented C11 XL1200 emulator.

**Target Emulator:** C11 XL1200 Emulator (`emu/`)  
**Reference Sources (local-only developer assets):** `genera-original/sys.sct/{i-sys,sys,l-sys,window,color,ifep,cp}/`, [`docs/hardware-reference/04-merlin-ii-core-and-vmebus.md`](hardware-reference/04-merlin-ii-core-and-vmebus.md), [`docs/hardware-reference/05-xl1200-workstation-peripherals.md`](hardware-reference/05-xl1200-workstation-peripherals.md)

---

## 1. Executive Summary & Strategy

Symbolics XL400 / XL1200 (Merlin-I / Merlin-II) workstations support two VMEbus color graphics subsystems in Genera 8.3:

1. **Univision UDC-3400** (third-party VMEbus board): Uses off-the-shelf components — three **Brooktree Bt458 RAMDACs** and an **Intel 82786** graphics coprocessor — and has **complete Lisp driver source code** in Genera 8.3 (`color/univision.lisp`, `color/univision-82786.lisp`, `color/vme-color.lisp`). On stock Genera 8.3 it is **dual-head only** (secondary color monitor paired with the B&W console).
2. **Symbolics FrameThrower (Photon + AVP)** (Symbolics VMEbus boardset): Uses custom Symbolics graphics ASICs (**Photon** framebuffer/DP-ALU/ASQ/VDP + **AVP** video processor) driven by compiled Ivory binaries (`color/framethrower/*.ibin`) and a 1.87 MB proprietary microcode blob (`microload-74.ibin`), plus an IFEP boot-time sync profile (`ifep/i328-framethrower.sync.~1~`). On stock Genera 8.3 it is the **sole active primary Color Console** (`framethrower-ccu-console`) as well as a dual-head secondary display.

### Recommended Order of Implementation
1. **Prerequisite — Shared Merlin-II VMEbus & VIC068 Bridge**: Implemented once via [`docs/vme-bus-plan.md`](vme-bus-plan.md) (`emu/src/vme_bus.c`, `VmeDeviceOps` registry, `IVORY_CORE_ABI_VERSION = 5U`), shared cleanly with [`docs/genera-pv.md`](genera-pv.md) using disjoint VME A32 slots.
2. **Phase 2 — Host SDL3 Secondary Display, `microui` UI, Snapshot & Debug Infrastructure** (shared presentation/inspection layer).
3. **Phase 3 — Univision UDC-3400** (fastest path to working 8-bit/24-bit/32-bit Genera Color System + overlays, with full Lisp source truth).
4. **Phase 4 — FrameThrower (Photon + AVP)** (staged: first IFEP `.sync` + `framethrower-ccu-console` direct mode, then Genera direct-framebuffer mode, then optional HLE of the `*MAIN-QUEUE*` / `PUSH-FRAME` command queue).

---

## 2. Core Emulator & ABI Invariants

All changes must preserve the invariants in [`emu/AGENTS.md`](../emu/AGENTS.md) and [`docs/vme-bus-plan.md`](vme-bus-plan.md):

- **Frozen hot-reload struct sizes**:
  - `sizeof(IvoryCpu) == 4096U`
  - `sizeof(MerlinBoard) == 278528U`
  - `sizeof(IvoryMem) == 32768U`
  - Both Univision (`0x9000_0000`) and FrameThrower attach as `VmeDeviceOps` cards on the shared `VmeBus *vme` pointer defined in [`docs/vme-bus-plan.md`](vme-bus-plan.md) — requiring **zero additional `_reserved` slots** in `MerlinBoard`.
- **Zero writable `.data`/`.bss`** in `emu/build/obj/core/*.o` (verified via `readelf -WS`).
- **Zero SDL dependencies in `libivory_core.so`**: The core renders active color scanout into a caller-provided RGBA8888 buffer through `IvoryCoreApi` v5 (`vme_get_display_info` / `vme_render_rgba`).
- **Strict reference provenance**: Derive all register addresses, bitfields, and semantics exclusively from `genera-original/sys.sct/`, `I_Machine/`, and `docs/hardware-reference/`.

---

## 3. Phase 1: Merlin-II VMEbus & VIC068 Bridge (Shared Foundation)

> **Extracted Specification**: The shared Merlin-II VMEbus & VIC068 bridge (`emu/src/vme_bus.c`, `VmeDeviceOps` registry, polled `0x88000000..0x880002FF` + shuffled `0x98/0xA8/0xB8_000080` access with big-endian VME lane placement, direct `PMA >= 0xC0000000` window with all 4 shuffle modes, VIC068 `BESR.VME-BERR` `#x20` at `0x8800022E`, and VME IRQ1–7 / `val == 8` IACK routing) is specified in [`docs/vme-bus-plan.md`](vme-bus-plan.md). Univision (`0x9000_0000`) and FrameThrower register directly onto that shared bus alongside `IVPV` (`0x1000_0000`).

---

## 4. Phase 2: Host SDL3 Multi-Screen, `microui` UI, CLI, Snapshot & Debug Support

### 4.1 Display Architecture (`emu/src/sdl_console.c`, `emu/src/ui_workbench.c`, `emu/src/main.c`)
- **Dual-head by default** when a color board is attached:
  - Window 1: Existing XL1200 monochrome B&W console (`1152×880` full or `1084×812` trimmed + `28 px` LED bezel + `28 px` `microui` top menu bar).
  - Window 2: **Color Monitor window** (dynamically resized from `VmeDisplayInfo`, e.g. `1280×1024` for Univision / FrameThrower Sony CADBuffer, `640×480` / `768×576` for NTSC/PAL), rendered via an `SDL_PIXELFORMAT_ARGB8888` streaming texture updated at 60 Hz when `dirty_seq` changes.
- **Single-head primary Color Console mode (`--color-primary`, FrameThrower + CCU only)**:
  - Gated specifically to **FrameThrower** (warn or error if combined with stock Univision; see Section 4.3).
  - Keeps **Merlin I/O Board 0 DUSCC Ch.A SLB** (`console_hw.c`) fully active for keyboard, mouse, beep, and SLB multiplexed serial; suppresses only the B&W SDL3 window (attaching the `microui` menu bar and LED bezel to the Color window, with an optional toggleable B&W debug view).
- **Workbench UI & Config Integration (`ui_workbench.c`, `emu_script.c`)**:
  - `Machine Setup` → `Firmware & Memory` (or `View` menu): Color board selector (`None` / `Univision UDC-3400` / `FrameThrower`) persisted in `(define-machine :color ...)`, plus `View -> Show Color Monitor` window toggle.
  - `Bug Dump` (`bug_report.c`): Automatically includes `color-screen.ppm` in the diagnostic `.zip` when a color board is active; `Video Recording` can optionally select the color head as capture target.
- **CLI options in `main.c`**:
  - `--color univision[:<hex_base>]` (default base `0x90000000`; dual-head only on stock Genera 8.3)
  - `--color framethrower[:<hex_base>]` (default base per `probe.ibin`)
  - `--color-primary` (single-head CCU mode; valid only with `--color framethrower`)
  - `--color-headless` (attach VME board without opening an SDL3 window — for automated tests)

### 4.2 Mouse on Color Displays (Multi-Screen, Cursor Rendering & SDL3 Input)
- **Single SLB mouse (`MAIN-MOUSE`)**: Genera drives one mouse (`*MAIN-MOUSE-WIRED-MOUSE*`) over Merlin I/O Board 0 DUSCC Ch.A SLB (`%TYPE-MOUSE-MOVE` / `%TYPE-MOUSE-SWITCH`, `i-sys/wired-console.lisp:297-314`). `wired-mouse-handle-motion` (`432-473`) runs at 60 Hz with Hawley velocity scaling (`676-684`: `2/3` X, `3/5` Y slow; `4/3` X, `6/5` Y fast above speed 80) into `(tv:mouse-x, tv:mouse-y)`, and `tv:mouse-process` applies it to whichever screen is `tv:mouse-sheet`.
- **No automatic edge-wrapping between screens**: Genera does not warp the pointer across monitor borders (`mouse-exit-target-mixin` in `window/mouse.lisp:2539-2630` is disabled by default via `*mouse-exit-target-global-enable* nil` and only displays corner exit-target windows on the same screen). Switching screens is always explicit or selection-triggered:
  1. **`Function-X`** (`color/genex/zoom.lisp.~166~:1565-1590`): `(tv:add-function-key #/X 'exchange-mouse-screen "Mouse to the next screen")`. Cycles `tv:all-the-screens` (optional numeric arg selects the Nth screen from the end), skipping screens that are not `:user-visible`, `tv:sheet-output-held-p`, or `:invisible-to-mouse-p` (unless `:turn-video-on-for-mouse` / `:turn-on-video-for-mouse` is set), and calls `(tv:mouse-set-sheet (car s))` (beeps if `tv:window-owning-mouse` is seized).
  2. **System Menu → `"Set Mouse Screen"`** (`window/sysmen.lisp:75-77, 344-359`): `SYSTEM-MENU-SET-MOUSE-SCREEN` (Left/Middle cycles exposed `:user-visible` screens on `MAIN-MOUSE`; Right opens `"Mouse onto:"` menu) → `tv:mouse-set-sheet`.
  3. **Programmatic / selection-triggered**: `tv:mouse-set-sheet` (`window/mouse.lisp:1211-1242`) enforces `(SHEET-ALL-EXPOSED NEW-SHEET)`, enables video (`(SEND SCR :SET-VIDEO-ON T)`), updates `MOUSE-SHEET`, **proportionally rescales `(MOUSE-X, MOUSE-Y)`** by `(SHEET-INSIDE-WIDTH NEW-SCREEN) / (SHEET-INSIDE-WIDTH OLD-SCREEN)` and the matching height ratio (e.g. `~1084×812` B&W ↔ `1280×1024` Color), discards clickahead, and resets the blinker. Also called by `:screen-select` when `:set-mouse-sheet-when-selected` is `T` (`window/screen.lisp:199-207`), `:from-parent` (`color/generic-overlay.lisp.~54~:395-404`, `color/common-color.lisp.~621~:2654-2662`), and `:from-overlay` (`generic-overlay.lisp:525-533`). (Genera 8.3 has no `color:select-color-screen`; only `color:find-color-screen` at `common-color.lisp:1825` and `Choose Color Screen` at `color/commands.lisp:88`.)
  4. **Overlay visibility**: `common-color-hardware-mixin` defaults `:turn-video-on-for-mouse nil` (`color/simple-color-hardware.lisp.~174~:192`). Univision creates `overlay-0-screen`, `overlay-1-screen` (`:invisible-to-mouse-p t`), `active-0-screen`, and `active-1-screen` (`:invisible-to-mouse-p t`) (`color/univision.lisp.~249~:971-1017`). `overlay-screen-parent-mixin :invisible-to-mouse-p` (`generic-overlay.lisp:453-456`) hides the color parent when independent overlays are enabled; `overlay-screen-mixin :invisible-to-mouse-p` (`326-328`) hides an overlay whose video is off.
- **No hardware cursor and no wired fast-tracking on any VME screen**:
  - `hardware-cursor-protocol` (`simple-color-hardware.lisp:122-128`) is only implemented by legacy 3600 `std-color-cursor-mixin` (`color/std-color.lisp.~343~:488-535`). Univision explicitly disables the Intel 82786 hardware cursor in `*82786-sync-program*` (`color/univision-82786.lisp.~194~:1359`, `#x007f ; video stat, cursor off, displ. on`, lines `1393-1396` 18 zeros). Neither Bt458 nor Photon uses a hardware cursor.
  - Native Merlin B&W (`1 bpp` local memory) permits wired fast-tracking (`window/screen.lisp:54`, `wired-mouse-handle-cursor` in `i-sys/wired-console.lisp:479-623`), but **every VME screen returns `nil` from `screen-permit-fast-tracking-p`**: `vme-graphics-mixin` (`color/vme-color.lisp.~130~:368,370`) covers Univision main/overlay and Photon screens, and `VME-DIRECT-GRAPHICS-MIXIN` (`window/l-screen-draw.lisp:1052`) covers `SINGLE-BIT-VME-DIRECT-MAIN-SCREEN`. In addition, `MOUSE-MAKE-CURSOR` (`window/mouse.lisp:399-427`) returns `NIL` for 8/32 bpp glyphs (`(< WIDTH (// 32 BITS-PER-PIXEL))`), forcing `(MOUSE-HALT-FAST-TRACKING MOUSE)` (`window/mouse.lisp:845-848`).
- **Software `TV:BLINKER` drawn via XOR directly into VRAM**:
  - `MOUSE-OVERSEER` / `MOUSE-DEFAULT-HANDLER` updates `MOUSE-BLINKER` (e.g. `MOUSE-CHARACTER-BLINKER`, `#\MOUSE:NW-ARROW`) via `(:BLINK CHARACTER-BLINKER)` (`window/blinkers.lisp:771-773`) → `(SHEET-DRAW-GLYPH ... BLINKER-ALU SHEET)`.
  - On 8/24/32-bit color screens, `BLINKER-ALU` is `*COLOR-XOR-BLINKER*` (`window/l-screen-draw.lisp:691-695, 704, 909`: `COLOR:GENERAL-SC-COLOR-ALU` with `:FILL-DATA #o5252525257 :PLANE-MASK -1 :ALU ALU-XOR`), drawn directly into the **main color framebuffer** (not an overlay plane). On 1-bit overlays and `single-bit-vme-direct-main-screen`, `BLINKER-ALU` is `TV:ALU-XOR` (`l-screen-draw.lisp:702-703`).
  - **Univision wide-stride clamping quirk**: `univision-mixin :init :before` (`univision.lisp:180-185`) sets `tv:width = 2048` and `right-margin-size = 768` (`SHEET-INSIDE-WIDTH = 1280`). `MOUSE-INPUT` (`window/mouse.lisp:548-555`) and `MOUSE-WARP` (`1252-1256`) clamp `MOUSE-X` to `[0, 2047]`, while `BLINKER :SET-CURSORPOS` (`window/blinkers.lisp:185-190`) clamps the visible glyph to `[0, 1280]`.
- **Dual-head SDL3 input contract**:
  - Forward SLB keyboard (including `Function-X`) and **relative** mouse deltas (`xrel, yrel`) + button states from **both** SDL3 windows into the single `console_hw.c` SLB Ch.A queue.
  - **Do not** synthesize a host cursor on the color window, **do not** couple host window focus to Genera's `tv:mouse-sheet`, and **do not** apply B&W-dimension absolute clamping or warping when the Color window is focused.
  - Ensure VME direct-window read-modify-write XOR (all shuffle modes `:none`/`:byte`/`:bit`) and 82786 GP / Photon HLE XOR glyph draws are bit-accurate so `*COLOR-XOR-BLINKER*` and `ALU-XOR` cursors draw and erase without artifacts.

### 4.3 Color Console / Console Box (CCU + Primary Color Console)
- **Hardware & Genera wiring**: The Symbolics **Color Console Unit (CCU / console box)** is a CRT-less desktop breakout box plugged into **Merlin I/O Board 0's standard console Hirose connector (DUSCC Ch.A SLB link)** (`xl_users_guide.txt:203-204, 246-248`; `i-sys/console.lisp:92-107`). It supplies the Symbolics keyboard, mouse, beep/volume, and an auxiliary multiplexed RS-232 serial port (`site_operations.txt:10800-10804`, 9600-8-N-1 for troubleshooting single-monitor color XL1200s). In Genera, `ccu-console-mixin` (`sys/console.lisp:386-476`) wraps a `keyboard-console` slot — on Merlin/XL1200, `find-console-device` (`i-sys/console.lisp:742-748`) passes `(make-primary-imach-vsbc-console 0)` so all keyboard, mouse, audio, volume, and SLB serial calls delegate to I/O Board 0 DUSCC Ch.A while video (`console-screen-create`, `tv:console-readjust-screen`, `bow-mode`, `brightness`, `wait-for-vertical-sync`) drives the VME color board.
- **NVRAM & disk label configuration**:
  - On XL1200/Merlin-II, Genera does not inspect the SLB `%TYPE-STATUS` subtype `2` switchpack (`i-sys/wired-console.lisp:324-330`; 3600 NBS `<4>` = CAD Buffer II Sony, `<2:1>` = B&W monitor) to select consoles (IO0 ID ROM byte `22` at `0x44016016` identifies B&W Philips/Sony). Instead, IFEP reads **`MERLIN-NVRAM-FEP-OPTIONS`** in MK48T02 NVRAM (`0x09000000..0x0900000F`, `i-sys/sysdef.lisp:2169-2209`):
    - `+0..+4`: `0x55`, `0xAA`, version `1`, size `16`, rotated-byte checksum over `+5..+15`
    - `+5` (`MERLIN-NVRAM-FEP-COLOR-SYSTEM-TYPE`): `0` = `None`, `1` = `Univision` (historical enum), `2` = `FrameThrower`
    - `+6` (`MERLIN-NVRAM-FEP-COLOR-SYSTEM-NUMBER`): `0..255` (board/base address selector)
    - `+7` (`SYNC-VERSION`), `+8` (`SYNC-NUMBER`): index into `.sync` file
    - `+9..+12`: serial console type (`0`=None, `1`=ASCII, `2`=X3.64), port, baud, bits; `+13..+15`: print-errors, play-music, device-prom-debugging
  - Disk label `labl-color-startup-dpn` (`l-sys/fep-stream.lisp:185, 568-653`, set via `si:install-color-startup-file` or FEP `Set Disk Label :Color System Startup File`) stores the DPN of `i328-framethrower.sync.~1~` (`"Sony 1280x1024 CADBuffer"`). Device PROM copies `BOOT-COLOR-STARTUP-FILE-DPN` and `BOOT-SELECTED-CONSOLE-TYPE` into `BOOT-DATA-AREA` (`i-sys/sysdf1.lisp:188-189`).
  - Persist `MERLIN-NVRAM-FEP-OPTIONS` (`+5 = 2`, valid checksum at `+4`) in `nvram_mk48t02.c` (`xl1200.nvram`), with an optional CLI/UI helper alongside FEP `Set FEP Options`. Keep `SLB %TYPE-STATUS` subtype 2 switchpack bit `<4>=1` (Sony) available if queried.
- **Stock Genera 8.3 primary-console support (Univision vs FrameThrower)**:
  - **Univision UDC-3400 is dual-head only on stock Genera 8.3**: `univision-ccu-console` (`i-sys/console.lisp:444-560`) is **commented out (`#|| ... ||#`)** (`find-console-device` at `745-748` still dispatches low-24-bit `#x100000` to an undefined `make-univision-ccu-console`), `cli::maybe-move-cad-buffer-console` (`sys/console.lisp:480-501`) checks only `framethrower-ccu-console` + `color:photon-fb-screen`, FEP `Set FEP Options :Color System Type` accepts only `{None, FrameThrower}` (`site_operations.txt:6732-6734`), `cp/fep-file-commands.lisp:1901-1902` installs only `FrameThrower.sync`, and `i328-kernel.fep.~44~` references `FrameThrower` only. Booting Univision as primary console is impossible without patching Genera and FEP.
  - **FrameThrower (`framethrower-ccu-console`, `i-sys/console.lisp:564-717`) is the sole active primary Color Console**, progressing through three stages:
    1. **IFEP cold boot**: Reads `MERLIN-NVRAM-FEP-OPTIONS` (`+5 = 2`, `+6..+8`), loads `i328-framethrower.sync.~1~` from `labl-color-startup-dpn` into Photon's dual sync banks, initializes Photon 1-bit plane mode, and runs the FEP Cold Load Stream on FrameThrower with SLB input from I/O Board 0 Ch.A. `SYS:MAIN-SCREEN-PARAMETERS` (`i-sys/sysdf1.lisp:342`, `i-sys/wired-screen.lisp:117-134`) returns a **`fixnum` VME A32 address** (low 24 bits `#x000000`) instead of `sys:physical-address` `0x48000000`.
    2. **Genera cold/warm boot (pre-Color)**: `initialize-main-console` (`i-sys/wired-screen.lisp:136-168`) clears VME VRAM via `sys:make-bus-address` and sets `tv:who-line-run-light-loc` to a VME fixnum (`si:set-run-light`/`clear-run-light` at `60-115` write via `sys:bus-write`). `find-console-device` (`i-sys/console.lisp:730-748`) instantiates `framethrower-ccu-console` wrapping `(make-primary-imach-vsbc-console 0)`. `set-framethrower-parameters` (`645-691`) writes `#o13 | (1<<8)` (1-bit plane mode) to Photon word `#o41001000` and programs RAMDAC `#o41001540` (CLUT entries 0/1 for BOW/brightness, read mask `CR4 = 1`, `CR5 = 0`). `console-screen-create` (`589-594`) creates `tv:single-bit-vme-direct-main-screen` + `tv:single-bit-vme-direct-who-line-screen`.
    3. **Upgrade when Color System loads**: `color/commands.lisp.~17~:144-145` calls `cli::maybe-move-cad-buffer-console` (`sys/console.lisp:480-501`), setting `color-loaded-p = t` and calling `tv:recompute-and-replace-screen` (`window/wholin.lisp:974-997`). `framethrower-ccu-console`'s `console-screen-create` (`i-sys/console.lisp:595-614`) clears `tv:who-line-run-light-loc`, registers `(:photon slotno)`, creates an 8-bit `color:photon-fb-screen` + `color:color-who-line-screen`, reparents all windows, and moves `tv:mouse-sheet` onto the new color `tv:main-screen`.

### 4.4 `IvoryCoreApi` Additions (`IVORY_CORE_ABI_VERSION = 5U`, shared with [`docs/vme-bus-plan.md`](vme-bus-plan.md))
Add opaque VME/color hooks to [`emu/include/ivory_core_api.h`](../emu/include/ivory_core_api.h):
- `vme_attach_univision(MerlinBoard *board, uint32_t base_addr)`
- `vme_attach_framethrower(MerlinBoard *board, uint32_t base_addr)`
- `vme_get_color_display_info(const MerlinBoard *board, uint32_t head_idx, VmeDisplayInfo *out)`
- `vme_render_color_rgba(MerlinBoard *board, uint32_t head_idx, uint32_t *rgba_out, uint32_t max_pixels)`

### 4.5 Debug & Snapshot Integration
- **`debug_ctl.c` / `scripts/xl1200-ctl.sh`**:
  - `color-status`: Prints attached VME color board(s), base address, resolution, bpp, LUT/overlay mode, active dirty/write counters, and 82786/ASQ status.
  - `dump-color-ppm <path>`: Dumps the current composited RGB24 color screen to a PPM image for headless visual verification.
- **`snapshot.c`**:
  - Add an optional tagged chunk (`SNAP_CHUNK_VME_COLOR`) storing board type, base address, register state, RAMDAC LUTs, overlay planes, and compressed/dirty-tracked color VRAM pages.

---

## 5. Phase 3: Univision UDC-3400 VMEbus Color Board

**Primary Sources (local-only Genera 8.3 tree):**
- `genera-original/sys.sct/color/univision.lisp.~249~`
- `genera-original/sys.sct/color/univision-82786.lisp.~194~`
- `genera-original/sys.sct/color/vme-color.lisp.~130~`
- `genera-original/sys.sct/color/imach-common-color.lisp.~32~`
- `genera-original/sys.sct/color/genex/zoom.lisp.~166~`
- `genera-original/sys.sct/i-sys/console.lisp` (lines 444–560, commented-out `univision-ccu-console` — dual-head only on stock Genera 8.3)

### 5.1 New Module: `emu/src/vme_univision.c`

#### A. Memory Map & Per-Buffer Shuffle Modes (16 MB VME A32 Window, Default Base `0x90000000`)

| Byte Offset | Size | VME Shuffle (`univision.lisp:601-625`) | Hardware Block |
| :--- | :--- | :---: | :--- |
| `+0x000000` | 4 B | `:none` | **Status Register**: `<31:16>` Board ID = `0xC000`, `<9>` `VBLANK` (set during vertical retrace; write `1` to clear), `<8>` `786_RESET`, `<5>` `VIDEO_ENB`, `<2>` `INT`, `<1>` `INT_ENB` |
| `+0x000004` | 4 B | `:none` | **Interrupt Vector Register** |
| `+0x000008` | 4 B | `:none` | **Control Register**: `<15:12>` `BUFFER_SELECT`, `<10>` `XMODE` (1 = 8-bit indexed / plane-selected, 0 = 24/32-bit truecolor), `<7:4>` `ZOOM`, `<3>` `BURST`, `<1>` `VSB_ENB` |
| `+0x00000C` | 4 B | `:none` | **Plane Mask Register** (32-bit write-enable mask applied to CPU writes into main framebuffer) |
| `+0x000100` | 16 B | `:none` | **Red Brooktree Bt458 RAMDAC** (`+0` Addr, `+4` Color Palette, `+8` Control Regs `0x04..0x07`, `+12` Overlay Palette; upper byte lanes `<31:8>` float high `0xFFFFFFxx`) |
| `+0x000110` | 16 B | `:none` | **Green Brooktree Bt458 RAMDAC** (same 4-register layout; owns full `:rgb` 8-bit palette when probed as `:triple`) |
| `+0x000120` | 16 B | `:none` | **Blue Brooktree Bt458 RAMDAC** (same 4-register layout) |
| `+0x000200` | 64 B | `:none` | **Intel 82786 Registers** (`+0x04` BIU Control, `+0x06` Refresh, `+0x08` VRAM Control, `+0x0A..0x0E` Priorities, `+0x20` GP Opcode, `+0x22/24` Link L/H, `+0x26` Status / `POLL` bit `#o200`, `+0x28/2A` PC L/H) |
| `+0x100000` | 256 KiB | **`:bit`** | **Overlay 0 Framebuffer** (1 bpp, `2048 × 1024` bit-addressed) |
| `+0x140000` | 256 KiB | **`:bit`** | **Overlay 1 Framebuffer** (1 bpp, `2048 × 1024` bit-addressed) |
| `+0x180000` | 512 KiB | `:none` | **82786 Display List SRAM** (accessed by Genera with `logxor index 1` halfword permutation) |
| `+0x800000` | 8 MiB | **`:byte`** (8 bpp) / **`:none`** (24/32 bpp) | **Main Framebuffer** (`2048 × 1024` pixels × 32 bpp; active visible area `1280 × 1024`; supports 8-bit, 24-bit, and 32-bit modes) |

#### B. Milestone 3a: Zero-GP Direct Framebuffer, Bt458 RAMDACs & Compositor
1. **Board Detection, Zero-GP Bring-Up & VSYNC**:
   - Return `0xC0000000 | status_low` at `+0x000000` so `find-univision-controllers` detects the board at `0x90000000`.
   - **Zero-GP Shortcut (`+0x226` `POLL = 1` + `remote-drawing-enabled = nil`)**: Before implementing the full Intel 82786 GP command-list interpreter (Milestone 3b), return `POLL = 1` (`0x0080` / `#o200`) in Intel 82786 Status (`+0x226`) so GP idle/halt probes never stall, and operate with `remote-drawing-enabled = nil` (`univision-82786.lisp:592, 826, 922`). Genera then draws every primitive directly into the VME main and overlay framebuffers using Ivory CPU instructions — delivering a complete 8-bit/24-bit/32-bit color display and overlays immediately in Milestone 3a.
   - Implement `plane-mask` (`+0x00000C`) gating on main framebuffer writes, and ensure the `0x59595959` `valid-byte-mask` probe (`univision.lisp:390-401`) reports all 4 bytes valid (`useful-bits-per-pixel = 32`, configurable to 24 or 8 if desired).
   - Advance a 60 Hz (`16,667 µs`) vertical retrace timer in `tick()`: latch `status-vblank` (`<9>`) so `:get-vertical-sync-with-timeout` succeeds immediately without spinning to timeout.
2. **Three Brooktree Bt458 RAMDACs (`imach-common-color.lisp:351-391`, `univision.lisp:698-762`)**:
   - **Floating-High Upper Byte Lanes (`0xF01` `ramdac-type` Probe)**: On UDC-3400 hardware, RAMDAC registers occupy only the low 8 bits (`<7:0>`) while upper lanes `<31:8>` float high (`0xFFFFFF00 | byte`). In `ramdac-type` (`imach-common-color.lisp:351-372`), Genera writes `0` to the address register, reads the data register 4 times, and inspects bits `<11:0>` of the address register: a triple-channel Bt458 auto-increments once every 3 RGB accesses (reaching `addr = 1` after 4 reads), so reading `0xFFFFFF01` yields **`0xF01` (`#o7401`) → `:triple`** (whereas a single-channel Bt457 returns `0xF03`/`0xF04` `#o7403`/`#o7404` → `:single`, and `0x000`/`0xFFF` → `:nonexistant`). Returning `0x00000001` without floating upper bits causes `ramdac-type` to fail with `:unknown`.
   - **Per-DAC State**: Each Bt458 maintains an 8-bit auto-incrementing address register, 2-bit RGB sub-cycle counter (0→1→2→0, incrementing address on wrap), 256×3×8 main LUT (R/G/B triplets), 4×3×8 overlay LUT, and control registers (`0x04` Read Mask `rmask`, `0x05` Blink Mask, `0x06` Command Register `cmd` — `<6>` color palette RAM enable, `<1:0>` overlay plane enables — `0x07` Test).
   - **`:triple` Green-Bt458 8-Bit Palette Ownership (`univision.lisp:703-741`)**: In `:independent` (24/32-bit truecolor) mode — or if `green-ramdac` is `:single` — Genera writes R, G, B channels independently across `red-ramdac`, `green-ramdac`, and `blue-ramdac`. In **8-bit indexed (`XMODE = 1`, non-`:independent`) mode** when `green-ramdac` is `:triple` (Bt458), Genera writes `:zero` to `red-ramdac` and `blue-ramdac` and programs the **entire 256×RGB main palette and 4×RGB overlay palette into `green-ramdac`** (`:rgb`).
3. **Scanout Compositor (`render_rgba`)**:
   - Reads visible `1280 × 1024` (with `x-pan`, `y-pan`, `x-zoom`, `y-zoom`, `y-wrap` from 82786/control state) from the `2048 × 1024` framebuffer:
     - **Truecolor (`XMODE = 0`)**: Extract R, G, B bytes from 32-bit pixel word, mask each byte with its RAMDAC's Read Mask `CR4` (`rmask`), and map through Red/Green/Blue Bt458 main LUTs.
     - **8-bit Indexed (`XMODE = 1`)**: Extract byte selected by `BUFFER_SELECT`, mask with `green-ramdac`'s `rmask`, and look up the full RGB triplet from `green-ramdac`'s 256×3 LUT when `green-ramdac` is `:triple` (or R/G/B across the three DACs in `:single` mode).
     - **Overlays & Opaque-Overlay Rule (`rmask` + `cmd[6] == 0 → ovl[0]`, `univision.lisp:743-762`)**: Combine 1-bit pixels from Overlay 0 (`bit 0`) and Overlay 1 (`bit 1`) and mask with Bt458 Command Register `CR6<1:0>` (`ov = raw_ov & (cmd & 3)`). If `ov != 0`, output overlay LUT entry `ovl[ov]`. If `ov == 0` **and `cmd[6] == 0`** (`CR6` bit 6 = Color Palette RAM Enable cleared, used by Genera's `:opaque` independent-overlay mode where `base-bit = #o0` instead of `#o100`), suppress the main framebuffer and output **`ovl[0]`** (opaque overlay background); otherwise output the main framebuffer pixel.

#### C. Milestone 3b: Intel 82786 Graphics Processor (GP) Engine
Genera's `82786-mixin` (`univision-82786.lisp`) builds command lists in `+0x180000` (mapped at 82786 internal address `0x280000`, with main FB at `0x000000`, overlay 0 at `0x200000`, overlay 1 at `0x240000`) and kicks execution by writing `GOTO` (`%82786-opcode = 0x02`) + `LINK_L/H`.

Implement a synchronous step/drain interpreter for the Intel 82786 GP opcodes in `%82786-opcodes` (`univision-82786.lisp:279-326`):
- **Control & Registers**: `NOOP` (`0x03`), `GOTO` (`0x02`), `CALL` (`0x0F`), `RETURN` (`0x17`), `GENERATE_INTERRUPT` (`0x0E`), `LOAD_REGISTER` (`0x34`), `DUMP_REGISTER` (`0x29`), `ENTER_PICK`/`EXIT_PICK` (`0x44`/`0x45`), HALT bit handling (`STATUS` `#o200` `POLL` set when halted). Hardware cursor remains disabled (Genera sets cursor off in `*82786-sync-program*` `#x007f` and draws its software `TV:BLINKER` via XOR).
- **State Setup**: `DEFINE_BITMAP` (`0x1A`), `DEFINE_CLIP_RECTANGLE` (`0x46`), `DEFINE_COLORS` (`0x3D`), `DEFINE_MASK_AND_BOOLEAN` (`0x41`), `DEFINE_TEXTURE_OPAQUE/TRANSPARENT` (`0x06`/`0x07`), `DEFINE_CHAR_SET_WORD/BYTE_MODE` (`0x0A`/`0x0B`), `DEFINE_CHAR_ORIENTATION` (`0x4E`), `DEFINE_CHARACTER_SPACE` (`0x4D`), `MOVE` (`0x4F`), `RELATIVE_MOVE` (`0x52`).
- **Drawing Primitives**: `DRAW_POINT` (`0x53`), `DRAW_INCREMENTAL_POINTS` (`0xB4`), `DRAW_LINE` (`0x54`), `DRAW_RECTANGLE` (`0x58`), `DRAW_POLYGON` (`0x73`), `DRAW_POLYLINE` (`0x74`), `DRAW_CIRCLE` (`0x8E`), `ARC_EXCLUSION/INCLUSION` (`0x68`/`0x69`), `SCAN_LINES` (`0xBA`), `BITBLT_WITHIN_BITMAP` (`0x64`), `BITBLT_BETWEEN_BITMAPS` (`0xAE`), `DRAW_STRING` / `DRAW_STRING_OPAQUE` (`0xA7`/`0xA6`).
- **Symbolics Custom Halt Opcodes** (`univision-82786.lisp:320-325`): `0xFF` (`set-plane-enable`), `0xFE` (`data-block`), `0xFD` (`stack-underflow`) — must halt with `POLL` (`#o200`) + `ILL_OP` (`#o100`) cleanly so Genera's Lisp driver intercepts and services them as designed.
- **Note on `set-fast-page-p` timing test** (`univision.lisp:307-350`): Genera benchmarks `BITBLT` via `time:fixnum-microsecond-time` (`< 0.425 µs/pixel` enables fast-page mode). Synchronous host execution completes fast enough to pass cleanly without division-by-zero (ensure `fin2 > start2` or realistic microsecond accounting).

---

## 6. Phase 4: Symbolics FrameThrower (Photon + AVP)

**Primary Sources (local-only Genera 8.3 tree):**
- `genera-original/sys.sct/i-sys/console.lisp` (lines 564–720, `framethrower-ccu-console`)
- `genera-original/sys.sct/color/photon.lisp.~119~` (`photon-fb-mixin`)
- `genera-original/sys.sct/ifep/i328-framethrower.sync.~1~`
- `genera-original/sys.sct/color/framethrower/sync/*.lisp*`
- Compiled `.ibin` drivers in `genera-original/sys.sct/color/framethrower/` (`probe.ibin`, `hardware-definitions.ibin`, `photon-hardware.ibin`, `photon-operations.ibin`, `avp-hardware.ibin`, `video.ibin`, `command-queue.ibin`, `initialization.ibin`) — to be disassembled cleanly via Genera's own `disassemble` or native `emu/` inspection tooling before coding.

### 6.1 Architectural Analysis & Risk Mitigation
FrameThrower is a multi-board VMEbus graphics system (1–4 **Photon** framebuffer/ALU boards + 1 **AVP** video processor board):
- **Photon board** contains: VMEbus interface & ID PROM, 32-bit VRAM (plane mode + pixel mode + component mode), 4× `DP-ALU` datapath ALUs, `VDP` video datapath, `RAMDAC-CONTROL-0..3` (4-channel palette/control), `MICROCODE-BANK-0/1` (dual-bank 32-bit sync microcode SRAM), and the **ASQ** (Address/Microcode Sequencer) that executes `microload-74.ibin` (1.87 MB).
- **AVP board** contains: `SYNC-SEQUENCER-BANK-0/1` (Am2910-based video sync microsequencer), `VIDEO-PROCESSOR-ADDRESS/DATA/COMMAND`, `MAIN-CONTROL`, `AVP-CONTROL`, `ID-PROM`.

Because `microload-74.ibin` is undocumented proprietary microcode for custom Symbolics ASICs, **full low-level emulation (LLE) of the ASQ microengine is high-risk and unnecessary for initial color bring-up**. Instead, implement FrameThrower in **three incremental milestones**:

### 6.2 Milestone 4a: Static Disassembly & Direct Console Bring-Up (`framethrower-ccu-console`)
1. **Reverse-engineer register map from Genera `.ibin`s** (one-time research step using Genera's disassembler or `emu/` inspection tooling):
   - Extract exact VME base addresses, ID PROM layout, and `PROBE-SYSTEM-SLOTS` signature from `probe.ibin`, `hardware-definitions.ibin`, `photon-hardware.ibin`, and `avp-hardware.ibin`.
   - Document the resulting register map in `docs/hardware-reference/07-vme-color-graphics.md`.
2. **Implement `emu/src/vme_framethrower.c` (Base Layer)**:
   - Photon ID PROM + VME slot probe response.
   - Direct plane-mode framebuffer (`#o41001000` word offset = mode register, `#o13 | (1<<8)` = 1-bit plane mode, as used by `set-framethrower-parameters` in `i-sys/console.lisp:645-691`), including `sys:bus-write` run-light visibility (`tv:who-line-run-light-loc`) during pre-Color `tv:single-bit-vme-direct-main-screen` boot.
   - Photon RAMDAC indirect interface (`#o41001540` index, `+1` map/bank select, `+2` control register write including `CR4` read mask `1` and `CR5 = 0`, `+3` 24-bit palette entry write for entries 0/1 BOW and brightness).
   - Dual-bank 32-bit sync microcode RAM (`MICROCODE-BANK-0/1`) so `i328-kernel.fep` can load `i328-framethrower.sync.~1~` (`Sony 1280×1024 CADBuffer`, 358+60 words per bank) from `labl-color-startup-dpn` without error and initialize FrameThrower as the primary cold-load console.

### 6.3 Milestone 4b: Genera Color System Direct-Drawing Mode (`remote-drawing-enabled = nil`)
- Implement Photon `DISPLAY-MEMORY-CONFIGURATION`, `VIDEO-CONFIGURATION`, `VIDEO-BACKTIMING`, `DP-CONFIGURATION` (pixel/component/plane addressing modes, plane mask, fill data 0/1), and `RAMDAC-CONTROL-0..3`.
- Support 8-bit indexed and 24/32-bit direct RGB VRAM scanout at `1280×1024` (Sony CADBuffer) plus NTSC/PAL/HDTV resolutions defined in `color/framethrower/sync/*.lisp`.
- Implement vertical-sync status / interrupt so `console-wait-for-vertical-sync` and Genera's color map updates work cleanly.
- With `remote-drawing-enabled` set to `nil` in `photon-fb-mixin` (`photon.lisp:162`), Genera falls back to Ivory CPU drawing directly into VME VRAM — giving a complete, authentic 24/32-bit FrameThrower color display without needing ASQ microcode execution.

### 6.4 Milestone 4c: Command Queue Acceleration (HLE vs LLE)
- Inspect `command-queue.ibin` and `interface-routines.ibin` (`*MAIN-QUEUE*`, `*VERTICAL-QUEUE*`, `*BIT-QUEUE*`, `PUSH-FRAME`) to catalog the command opcodes sent from Lisp to the ASQ.
- **Recommended approach — Command-Queue HLE**:
  - Accept microcode downloads into `MICROCODE-BANK-0/1` / ASQ RAM without faulting.
  - When Genera writes a new queued frame pointer to `ASQ-COMMUNICATION` / `*MAIN-QUEUE*`, intercept the command packet in C, execute the requested operation (`BITBLT`, rectangle fill, line, font glyph, sync/RAMDAC register update, return-value writeback) directly on Photon VRAM, and advance the queue consumer pointer / signal completion.
  - This unlocks full `remote-drawing-enabled = t` performance without needing to reverse-engineer 1.87 MB of custom ASIC microcode.
- **AVP (Optional)**: Stub AVP ID PROM + `SYNC-SEQUENCER-BANK-0/1` + `AVP-CONTROL` so `ft::probe-system-slots` can optionally report an AVP board if needed by video/genlock diagnostics.

---

## 7. Verification & Acceptance Criteria

### 7.1 Automated Unit Tests (`emu/tests/test_vme_color.c`)
- **VMEbus**: Direct window `0xC0000000..0xFFFFFFFF` address calculation, all 4 shuffle modes, polled 8/16/32-bit reads & writes, unmapped address VME-BERR latching in `vic-bus-error-status`.
- **Univision**: Board ID `#xC000` probe, `0x59595959` byte-mask test, plane-mask write gating, Bt458 floating-high `0xF01` (`#o7401`) `ramdac-type` probe, `:triple` green-Bt458 8-bit RGB LUT ownership, `rmask` + `cmd[6] == 0 → ovl[0]` opaque overlay compositing, `+0x226` `POLL = 1` zero-GP Milestone 3a path, per-buffer shuffles (`:byte` 8 bpp / `:none` 32 bpp / `:bit` overlays), and Milestone 3b 82786 GP command-list execution (`DEFINE_BITMAP`, `DRAW_RECTANGLE`, `DRAW_LINE`, `BITBLT_WITHIN_BITMAP`, `BITBLT_BETWEEN_BITMAPS`, custom halt opcodes `#xFF`/`#xFE`).
- **FrameThrower**: ID-PROM probe, RAMDAC indirect palette writes (`#o41001540`), plane-mode register (`#o41001000`), loading `i328-framethrower.sync.~1~` into dual microcode banks, 1-bit & 32-bit RGBA scanout verification.

### 7.2 End-to-End Genera 8.3 Verification
1. **Univision E2E**:
   - Boot Genera 8.3 with `--color univision`.
   - Evaluate `(color:find-univision-controllers)` → detects `(:univision #x90000000 nil)`.
   - Create an 8-bit and 32-bit color screen (`color:make-color-screen`), draw primitives and windows, verify via `dump-color-ppm` and interactive SDL3 Color window.
   - Test both `remote-drawing-enabled = nil` (CPU direct) and `t` (82786 GP accelerated).
2. **FrameThrower E2E**:
   - Configure `MERLIN-NVRAM-FEP-OPTIONS` (`+5 = 2` FrameThrower, valid checksum at `+4`) and install `i328-framethrower.sync.~1~` on FEP disk (`Install Color Startup File` → `labl-color-startup-dpn`), cold-boot with `--color framethrower --color-primary`, and verify IFEP initializes the Sony 1280×1024 display and renders the cold-load stream with SLB input on I/O Board 0 Ch.A.
   - Boot Genera 8.3, verify 1-bit `framethrower-ccu-console` (`tv:single-bit-vme-direct-main-screen`), then load Color System and verify `cli::maybe-move-cad-buffer-console` upgrades the console to 8-bit `color:photon-fb-screen` + `color:color-who-line-screen` with working software XOR mouse cursor and `dump-color-ppm` output.

### 7.3 Build & ABI Hygiene Gates
After every phase:
```bash
make -C emu clean all test test-e2e
readelf -WS emu/build/obj/core/*.o | awk '$2==".data" || $2==".bss" { if ($6 != "000000") exit 1 }'
```
- Confirm `sizeof(IvoryCpu) == 4096`, `sizeof(MerlinBoard) == 278528`, `sizeof(IvoryMem) == 32768`.
- Confirm `libivory_core.so` exports only `ivory_core_get_api` and has zero `libSDL3` linkage (`ldd emu/build/libivory_core.so`).

---

## 8. File Impact Summary

| File | Action | Purpose |
|---|---|---|
| `emu/include/ivory_hw.h` | Edit | Merlin-II VME/VIC068 register offsets, Univision & FrameThrower hardware constants |
| `emu/include/ivory_emu.h` | Edit | `VmeBus *vme` in `MerlinBoard` (using 1 `_reserved` slot), `VmeDisplayInfo` |
| `emu/include/ivory_core_api.h` | Edit | Bump `IVORY_CORE_ABI_VERSION` to `5U`, add VME attach & color scanout API |
| `emu/src/vme_bus.c` | New | Merlin-II VMEbus bridge (direct window, polled access, shuffle, VIC068 BERR/IRQ) |
| `emu/src/vme_univision.c` | New | Univision UDC-3400 (registers, 3× Bt458 RAMDACs, overlays, Intel 82786 GP engine) |
| `emu/src/vme_framethrower.c` | New | Symbolics FrameThrower (Photon ID PROM, RAMDAC, sync banks, VRAM, HLE queue) |
| `emu/src/merlin.c`, `mem.c` | Edit | Route VIC068 polled registers and `PMA >= 0xC0000000` direct VME window to `vme_bus.c` |
| `emu/src/sdl_console.c`, `ui_workbench.c`, `main.c` | Edit | Secondary SDL3 color display window, `microui` UI toggles, `--color` CLI flags |
| `emu/src/debug_ctl.c`, `bug_report.c`, `snapshot.c` | Edit | `color-status`, `dump-color-ppm`, `color-screen.ppm` in bug dumps, and `SNAP_CHUNK_VME_COLOR` |
| `emu/tests/test_vme_color.c` | New | Unit tests for VMEbus, Univision, and FrameThrower |
| `docs/hardware-reference/07-vme-color-graphics.md` | New | Register reference for VMEbus, UDC-3400, and disassembled FrameThrower `.ibin`s |
