# Color Graphics Implementation Plan: VMEbus, Univision UDC-3400 & Symbolics FrameThrower

> **Status: `[DONE]` (Milestones 3a–3b & 4a–4c) / Milestone 4d ASQ LLE `[PROPOSED]`** — Univision UDC-3400 (Milestones 3a & 3b), Symbolics FrameThrower (Milestones 4a–4c + `--color-primary` CCU Console), Dual/Multi-Head SDL3, and Static Disassembly (`07-vme-color-graphics.md`) are `[DONE]` on the shared Merlin-II VMEbus & VIC068 bridge in [`docs/plans/vme-bus-plan.md`](vme-bus-plan.md) (`IVORY_CORE_ABI_VERSION = 5U`). Follow-on **Milestone 4d** (strict 4-board 56-bit ASQ LLE, Core ABI v6, `VFT0` v3, `IvoryCheckpoint` COW rewind, and Phase 2 opt-in TI `TMS34082` FPU) is proposed in [`docs/designs/framethrower-lle-design.md`](../designs/framethrower-lle-design.md). Live implementation: [`emu/include/ivory_framethrower.h`](../../emu/include/ivory_framethrower.h), [`emu/src/vme/vme_univision.c`](../../emu/src/vme/vme_univision.c), [`emu/src/ft/vme_framethrower.c`](../../emu/src/ft/vme_framethrower.c), [`emu/tests/test_vme_color.c`](../../emu/tests/test_vme_color.c), and [`emu/tests/test_vme_framethrower.c`](../../emu/tests/test_vme_framethrower.c). See [`docs/ROADMAP.md`](../ROADMAP.md) for overall sequencing and [`docs/hardware-reference/07-vme-color-graphics.md`](../hardware-reference/07-vme-color-graphics.md) for the complete FrameThrower hardware/protocol specification.

**Target Emulator:** C11 XL1200 Emulator (`emu/`)  
**Reference Sources (local-only developer assets):** `genera-original/sys.sct/{i-sys,sys,l-sys,window,color,ifep,cp}/`, [`docs/hardware-reference/04-merlin-ii-core-and-vmebus.md`](../hardware-reference/04-merlin-ii-core-and-vmebus.md), [`docs/hardware-reference/05-xl1200-workstation-peripherals.md`](../hardware-reference/05-xl1200-workstation-peripherals.md), [`docs/hardware-reference/07-vme-color-graphics.md`](../hardware-reference/07-vme-color-graphics.md)

---

## 1. Executive Summary & Strategy

Symbolics XL400 / XL1200 (Merlin-I / Merlin-II) workstations support two VMEbus color graphics subsystems in Genera 8.3:

1. **Univision UDC-3400** (third-party VMEbus board): Uses off-the-shelf components — three **Brooktree Bt458 RAMDACs** and an **Intel 82786** graphics coprocessor — and has **complete Lisp driver source code** in Genera 8.3 (`color/univision.lisp`, `color/univision-82786.lisp`, `color/vme-color.lisp`). On stock Genera 8.3 it is **dual-head only** (secondary color monitor paired with the B&W console).
2. **Symbolics FrameThrower (Photon + AVP)** (Symbolics VMEbus boardset): Uses custom Symbolics graphics ASICs (**Photon** framebuffer/DP-ALU/ASQ/VDP + **AVP** video processor) driven by compiled Ivory binaries (`color/framethrower/*.ibin`) and a 1.87 MB proprietary microcode blob (`microload-74.ibin`), plus an IFEP boot-time sync profile (`ifep/i328-framethrower.sync.~1~`). On stock Genera 8.3 it is the **sole active primary Color Console** (`framethrower-ccu-console`) as well as a dual-head secondary display.

### Recommended Order of Implementation
1. **`[DONE]` Prerequisite — Shared Merlin-II VMEbus & VIC068 Bridge**: Implemented via [`docs/plans/vme-bus-plan.md`](vme-bus-plan.md) (`emu/src/vme/vme_bus.c`, `VmeDeviceOps` registry, `IVORY_CORE_ABI_VERSION = 5U`), shared cleanly with [`docs/genera-pv.md`](../genera-pv.md) using disjoint VME A32 slots.
2. **`[DONE]` Phase 2 — Host SDL3 Secondary Display, `microui` UI, Snapshot & Debug Infrastructure**: Dual-head SDL3 color display, single-SLB mouse/keyboard routing, `color-dump`, and UI toggles.
3. **`[DONE]` Phase 3 — Univision UDC-3400 (Milestones 3a & 3b)**: Complete 8-bit/24-bit/32-bit direct framebuffer, 3× Bt458 RAMDACs, overlays, full Intel 82786 GP command-list interpreter, and DP pan/zoom/wraparound in `emu/src/vme/vme_univision.c`.
4. **`[DONE]` Phase 4a–4c — FrameThrower (Photon + AVP) Bring-Up & 41-Opcode HLE**: Static disassembly of all 16 `.ibin` drivers + `i328-framethrower.sync.~1~` (`docs/hardware-reference/07-vme-color-graphics.md`) and C11 `emu/src/ft/vme_framethrower.c` milestones 4a (`framethrower-ccu-console` + `--color-primary`), 4b (`remote-drawing-enabled = nil` + 5-opcode ASQ handshake + 10-word BIT scanout), and 4c (`*MAIN-QUEUE*` 41-opcode Command-Queue HLE) are implemented and verified against live Genera 8.3.
5. **`[PROPOSED]` Phase 4d — FrameThrower Strict 4-Board ASQ LLE & Optional TI `TMS34082` FPU**: Specified in [`docs/designs/framethrower-lle-design.md`](../designs/framethrower-lle-design.md) (Core ABI v6), preserving the 41-opcode HLE as `--framethrower-mode auto` default on unmodified stock microcode while adding full 56-bit per-board ASQ LLE (`--framethrower-mode lle`, all 289 opcodes + 248 diagnostics + custom microcode), `VFT0` v3 snapshots, `IvoryCheckpoint` COW rewind, and Phase 2 opt-in TI `TMS34082` FPU execution.

---

## 2. Core Emulator & ABI Invariants

All changes must preserve the invariants in [`emu/AGENTS.md`](../../emu/AGENTS.md) and [`docs/plans/vme-bus-plan.md`](vme-bus-plan.md):

- **Frozen hot-reload struct sizes**:
  - `sizeof(IvoryCpu) == 4096U`
  - `sizeof(MerlinBoard) == 278528U`
  - `sizeof(IvoryMem) == 32768U`
  - Both Univision (`0x9000_0000`) and FrameThrower attach as `VmeDeviceOps` cards on the shared `VmeBus *vme` pointer defined in [`docs/plans/vme-bus-plan.md`](vme-bus-plan.md) — requiring **zero additional `_reserved` slots** in `MerlinBoard`.
- **Zero writable `.data`/`.bss`** in `emu/build/obj/core/*.o` (verified via `readelf -WS`).
- **Zero SDL dependencies in `libivory_core.so`**: The core renders active color scanout into a caller-provided RGBA8888 buffer through `IvoryCoreApi` v5 (`vme_get_display_info` / `vme_render_rgba`).
- **Strict reference provenance**: Derive all register addresses, bitfields, and semantics exclusively from `genera-original/sys.sct/`, `I_Machine/`, and `docs/hardware-reference/`.

---

## 3. Phase 1: Merlin-II VMEbus & VIC068 Bridge (Shared Foundation)

> **Extracted Specification**: The shared Merlin-II VMEbus & VIC068 bridge (`emu/src/vme/vme_bus.c`, `VmeDeviceOps` registry, polled `0x88000000..0x880002FF` + shuffled `0x98/0xA8/0xB8_000080` access with big-endian VME lane placement, direct `PMA >= 0xC0000000` window with all 4 shuffle modes, VIC068 `BESR.VME-BERR` `#x20` at `0x8800022E`, and VME IRQ1–7 / `val == 8` IACK routing) is specified in [`docs/plans/vme-bus-plan.md`](vme-bus-plan.md). Univision (`0x9000_0000`) and FrameThrower (`0x2000_0000` secondary / `0x0000_0000` CCU primary) register directly onto that shared bus alongside `IVPV` (`0xFE00_0000`) and `IVFB` (`0xF800_0000`).

---

## 4. Phase 2: Host SDL3 Multi-Screen, `microui` UI, CLI, Snapshot & Debug Support

### 4.1 Display Architecture (`emu/src/ui/sdl_console.c`, `emu/src/ui/ui_workbench.c`, `emu/src/shell/main.c`)
- **Dual-head by default** when a color board is attached:
  - Window 1: Existing XL1200 monochrome B&W console (`1152×880` full or `1084×812` trimmed + `28 px` LED bezel + `28 px` `microui` top menu bar).
  - Window 2: **Color Monitor window** (dynamically resized from `VmeDisplayInfo`, e.g. `1280×1024` for Univision / FrameThrower Sony CADBuffer, `640×480` / `768×576` for NTSC/PAL), rendered via an `SDL_PIXELFORMAT_ARGB8888` streaming texture updated at 60 Hz when `dirty_seq` changes.
- **Single-head primary Color Console mode (`--color-primary`, FrameThrower + CCU only)**:
  - Gated specifically to **FrameThrower** (warn or error if combined with stock Univision; see Section 4.3).
  - Keeps **Merlin I/O Board 0 DUSCC Ch.A SLB** (`console_hw.c`) fully active for keyboard, mouse, beep, and SLB multiplexed serial; suppresses only the B&W SDL3 window (attaching the `microui` menu bar and LED bezel to the Color window, with an optional toggleable B&W debug view).
- **Workbench UI & Config Integration (`ui_workbench.c`, `emu_script.c`)**:
  - `Machine Setup` → `Firmware & Memory` (or `View` menu): Color board selector (`None` / `Univision UDC-3400` / `FrameThrower`) plus FrameThrower board-count toggle (`FT: Auto (4B/1B)` / `FT: 4 Boards` / `FT: 1 Board`) persisted in `(define-machine :color ... :framethrower-boards ...)`, plus `View -> Show Color Monitor` window toggle.
  - `Bug Dump` (`bug_report.c`): Automatically includes `color-screen.ppm` in the diagnostic `.zip` when a color board is active; `Video Recording` can optionally select the color head as capture target.
- **CLI options in `main.c`**:
  - `--color univision[:<hex_base>]` (default base `0x90000000`; dual-head only on stock Genera 8.3)
  - `--color framethrower[:<hex_base>][:1b|:4b]` (default base `0x20000000` dual-head auto 4-board / `0x00000000` with `--color-primary` CCU auto 1-board)
  - `--framethrower-boards <auto|1|4>` (explicit override for FrameThrower Photon board count)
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
  - Disk label `labl-color-startup-dpn` (word 55, `l-sys/fep-stream.lisp:185, 568-653`, set via `si:install-color-startup-file` or FEP `Set Disk Label :Color System Startup File`) stores the DPN of `i328-framethrower.sync.~1~` (`"Sony 1280x1024 CADBuffer"`). Device PROM copies `BOOT-COLOR-STARTUP-FILE-DPN` (`VMA-BOOT-COLOR-STARTUP-DPN` `0xF8000F37`, with `(unit << 27)`) and `BOOT-SELECTED-CONSOLE-TYPE` into `BOOT-DATA-AREA` (`i-sys/sysdf1.lisp:188-189`).
  - **Implemented CCU Cold-Boot Plumbing** (verified on MiSTer `boot0.vhd` with both stock `fep330/rom.dump` and clean-room `prom/build/custom-rom.dump`):
    - **SLB switchpack (`console_hw.c`)**: Dynamically returns **`0x17`** (bit `<0>` = 1 CCU attached, bit `<4>` = 1 Sony default) when FrameThrower CCU primary is enabled, vs **`0x06`** for B&W monitor.
    - **MK48T02 NVRAM (`nvram_mk48t02.c` + `main.c`)**: Fixed Bank 0 FEP options rotated-byte checksum (`0xFF` for blank options instead of invalid `0x00`), and auto-populates FrameThrower Sony CCU defaults (`type=2, sys=0, sync_ver=2, sync_num=1`, checksum **`0xED`**) when CCU primary is enabled with blank or non-FrameThrower NVRAM (preserving custom valid FrameThrower options, and restoring B&W defaults when CCU is disabled).
    - **Clean-room Boot PROM (`prom/src/fepfs-boot.lisp`)**: Copies disk label word 55 (`labl-color-startup-dpn`) into `VMA-BOOT-COLOR-STARTUP-DPN` (`0xF8000F37`) with `(unit << 27)` so `I333-kernel.fep` boots directly onto the FrameThrower CCU console.
- **Stock Genera 8.3 primary-console support (Univision vs FrameThrower)**:
  - **Univision UDC-3400 is dual-head only on stock Genera 8.3**: `univision-ccu-console` (`i-sys/console.lisp:444-560`) is **commented out (`#|| ... ||#`)** (`find-console-device` at `745-748` still dispatches low-24-bit `#x100000` to an undefined `make-univision-ccu-console`), `cli::maybe-move-cad-buffer-console` (`sys/console.lisp:480-501`) checks only `framethrower-ccu-console` + `color:photon-fb-screen`, FEP `Set FEP Options :Color System Type` accepts only `{None, FrameThrower}` (`site_operations.txt:6732-6734`), `cp/fep-file-commands.lisp:1901-1902` installs only `FrameThrower.sync`, and `i328-kernel.fep.~44~` references `FrameThrower` only. Booting Univision as primary console is impossible without patching Genera and FEP.
  - **FrameThrower (`framethrower-ccu-console`, `i-sys/console.lisp:564-717`) is the sole active primary Color Console**, progressing through three stages:
    1. **IFEP cold boot**: Reads `MERLIN-NVRAM-FEP-OPTIONS` (`+5 = 2`, `+6..+8`), loads `i328-framethrower.sync.~1~` from `labl-color-startup-dpn` into Photon's dual sync banks, initializes Photon 1-bit plane mode, and runs the FEP Cold Load Stream on FrameThrower with SLB input from I/O Board 0 Ch.A. `SYS:MAIN-SCREEN-PARAMETERS` (`i-sys/sysdf1.lisp:342`, `i-sys/wired-screen.lisp:117-134`) returns a **`fixnum` VME A32 address** (low 24 bits `#x000000`) instead of `sys:physical-address` `0x48000000`.
    2. **Genera cold/warm boot (pre-Color)**: `initialize-main-console` (`i-sys/wired-screen.lisp:136-168`) clears VME VRAM via `sys:make-bus-address` and sets `tv:who-line-run-light-loc` to a VME fixnum (`si:set-run-light`/`clear-run-light` at `60-115` write via `sys:bus-write`). `find-console-device` (`i-sys/console.lisp:730-748`) instantiates `framethrower-ccu-console` wrapping `(make-primary-imach-vsbc-console 0)`. `set-framethrower-parameters` (`645-691`) writes `#o13 | (1<<8)` (1-bit plane mode) to Photon word `#o41001000` and programs RAMDAC `#o41001540` (CLUT entries 0/1 for BOW/brightness, read mask `CR4 = 1`, `CR5 = 0`). `console-screen-create` (`589-594`) creates `tv:single-bit-vme-direct-main-screen` + `tv:single-bit-vme-direct-who-line-screen`.
    3. **Upgrade when Color System loads (why CCU defaults to 1-board)**: `color/commands.lisp.~17~:144-145` calls `cli::maybe-move-cad-buffer-console` (`sys/console.lisp:480-501`), setting `color-loaded-p = t` and calling `tv:recompute-and-replace-screen` (`window/wholin.lisp:974-997`). `framethrower-ccu-console`'s `console-screen-create` (`i-sys/console.lisp:595-614`) clears `tv:who-line-run-light-loc`, registers `(:photon slotno)`, creates an **8-bit** (`:bits-per-pixel 8`) `color:photon-fb-screen` + `color:color-who-line-screen`, reparents all windows, and moves `tv:mouse-sheet` onto the new color `tv:main-screen`. Because Genera 8.3's FrameThrower driver (`FT:SPAN-FOR-WIDTH` / `FT:INITIALIZE-FRAMEBUFFER`) explicitly rejects 8bpp on multi-board systems (`Error: Specifying 8 bits per pixel for a multi board system not allowed yet`), auto board selection defaults `--color-primary` to **1-board (`:SINGLE-BOARD`)** while defaulting secondary `--color framethrower` to **4-board (`:FOUR-BOARD`)**.

### 4.4 `IvoryCoreApi` Additions (`IVORY_CORE_ABI_VERSION = 5U`, shared with [`docs/plans/vme-bus-plan.md`](vme-bus-plan.md))
Opaque VME/color hooks exposed in [`emu/include/ivory_core_api.h`](../../emu/include/ivory_core_api.h):
- `vme_univision_attach(MerlinBoard *board, uint32_t vme_base, uint32_t width, uint32_t height, uint8_t default_bpp, uint32_t *out_slot)`
- `vme_framethrower_attach(MerlinBoard *board, uint32_t vme_base, uint32_t width, uint32_t height, bool ccu_primary, uint32_t *out_slot)`
- `vme_bus_get_display_info(const VmeBus *bus, uint32_t slot_index, uint32_t head_idx, VmeDisplayInfo *out)`
- `vme_bus_render_rgba(const VmeBus *bus, uint32_t slot_index, uint32_t head_idx, uint32_t *rgba_out, uint32_t max_pixels)`

### 4.5 Debug & Snapshot Integration
- **`debug_ctl.c` / `scripts/xl1200-ctl.sh`**:
  - `vme-list`: Prints attached VMEbus slots (including Univision / FrameThrower / IVPV / IVFB), base address, size, display head geometry/bpp, and IRQ masks.
  - `color-dump [head] <path.ppm>`: Dumps the current composited RGB24 color screen head (`0..3`) to a P6 PPM image for headless visual verification.
- **`snapshot.c`**:
  - Tagged trailing chunks (`VME0` / `SNAP_CHUNK_VME_MAGIC`) storing per-card state (board type, base address, register state, RAMDAC LUTs, overlay planes, and sparse/compressed color VRAM pages). Shipped FrameThrower `VME0` snapshot format v2 supports both 1-board (8 MiB) and 4-board (32 MiB) sparse snapshots; Milestone 4d ([`docs/designs/framethrower-lle-design.md`](../designs/framethrower-lle-design.md)) extends `IvoryCoreApi` to ABI v6 (`FrameThrowerConfig`, `VmeDeviceOps.peek`/`.on_rebind`), adds tagged `VFT0` v3 with read-only v2 upgrade, and integrates FrameThrower bulk pages into `IvoryCheckpoint` (`Ctrl+F5`) COW rewind.

---

## 5. Phase 3: Univision UDC-3400 VMEbus Color Board

**Primary Sources (local-only Genera 8.3 tree):**
- `genera-original/sys.sct/color/univision.lisp.~249~`
- `genera-original/sys.sct/color/univision-82786.lisp.~194~`
- `genera-original/sys.sct/color/vme-color.lisp.~130~`
- `genera-original/sys.sct/color/imach-common-color.lisp.~32~`
- `genera-original/sys.sct/color/genex/zoom.lisp.~166~`
- `genera-original/sys.sct/i-sys/console.lisp` (lines 444–560, commented-out `univision-ccu-console` — dual-head only on stock Genera 8.3)

### 5.1 New Module: `emu/src/vme/vme_univision.c`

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

#### B. Milestone 3a: Zero-GP Direct Framebuffer, Bt458 RAMDACs & Compositor `[DONE]`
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

#### C. Milestone 3b: Intel 82786 Graphics Processor (GP) Engine & Display Processor (DP) `[DONE]`
Genera's `82786-mixin` (`univision-82786.lisp`) builds command lists in `+0x180000` (mapped at 82786 internal address `0x280000`, with main FB at `0x000000`, overlay 0 at `0x200000`, overlay 1 at `0x240000`) and kicks execution by writing `GOTO` (`%82786-opcode = 0x02`) + `LINK_L/H`.

Implemented in `emu/src/vme/vme_univision.c` (verified by `12/12` unit tests in `emu/tests/test_vme_color.c` on Linux and Windows/Wine):
- **BIU / GP / DP Register Space (`+0x200..+0x27F`)**: 128 B big-endian 16-bit register block covering BIU Control (`+0x204`, clearing unmasked non-`GPOLL` status bits after `GSTAT`), Refresh (`+0x206`), VRAM Control (`+0x208`), GP `GR0`/`LINK_L/H`/`GSTAT`/`PC_L/H`, and DP `LD RG`/`LD ALL` (42 words)/`DMP RG`/`DMP ALL` + Strip 0 Descriptor.
- **Control & Registers** (guarded by a `262,144`-step cap): `NOOP` (`0x03`), `GOTO` (`0x02`), `CALL` (`0x0F`), `RETURN` (`0x17`), `GENERATE_INTERRUPT` (`0x0E`, raising `GINT` + `UNIVISION_STATUS_INT` + VME IRQ4/IACK when unmasked in `GIMR` and `INT_ENB` is set), `LOAD_REGISTER` (`0x34`), `DUMP_REGISTER` (`0x29`, C-step & D-step IDs), `ENTER_PICK`/`EXIT_PICK` (`0x44`/`0x45`), and `GECL=1` HALT (`GPOLL` `#o200`). Hardware cursor remains disabled (Genera sets cursor off in `*82786-sync-program*` `#x007f` and draws its software `TV:BLINKER` via XOR).
- **State Setup**: `DEFINE_BITMAP` (`0x1A` — 1/2/4/8 bpp, `GIBMD` on invalid params), `DEFINE_CLIP_RECTANGLE` (`0x46` + `GBMOV`), `DEFINE_COLORS` (`0x3D`), `DEFINE_MASK_AND_BOOLEAN` (`0x41`, all 16 ROPs + pixel bitmask), `DEFINE_TEXTURE_OPAQUE`/`TRANSPARENT` (`0x06`/`0x07`), `DEFINE_CHAR_SET_WORD`/`BYTE_MODE` (`0x0A`/`0x0B`), `DEFINE_CHAR_ORIENTATION` (`0x4E`), `DEFINE_CHARACTER_SPACE` (`0x4D`), `MOVE` (`0x4F`), `RELATIVE_MOVE` (`0x52`).
- **Drawing Primitives**: `DRAW_POINT` (`0x53`), `DRAW_INCREMENTAL_POINTS` (`0xB4`), `DRAW_LINE` (`0x54`/`0x55`), `DRAW_RECTANGLE` (`0x58`, zero double-drawn corners), `DRAW_POLYGON` (`0x73`), `DRAW_POLYLINE` (`0x74`), `DRAW_CIRCLE` (`0x8E`, CCW midpoint, zero duplicates), `ARC_EXCLUSION`/`ARC_INCLUSION` (`0x68`/`0x69`), `SCAN_LINES` (`0xBA`), `BITBLT_WITHIN_BITMAP` (`0x64`, 4-way overlap safe + `GBCOV`), `BITBLT_BETWEEN_BITMAPS` (`0xAE`, 9-word Intel format), `EBITBLT` (`0xD4..0xD7`), and `DRAW_STRING`/`DRAW_STRING_OPAQUE`/`RV` (`0xA6..0xA9`, byte/word mode, all 4 rotations/paths, S-bit overstrike, T-bit trap `GCTP`).
- **Symbolics Custom Halt Opcodes** (`univision-82786.lisp:320-325`): `0xFF` (`set-plane-enable`), `0xFE` (`data-block`), `0xFD` (`stack-underflow`), and invalid opcodes halt cleanly with `GSTAT = GPOLL (0x80) | GRCD (0x40)` and `PC` at the halting word.
- **Display Processor (DP) & Timing**: `render_rgba` honors live `x-pan`, `y-pan`, `y-wrap` (from DP Strip 0 Descriptor `dp_regs[0x0E..0x0F]`), `y-zoom` (`dp_regs[0x11]<5:0> + 1`), `x-zoom` (`CONTROL<7:4>` or `dp_regs[0x11]<13:8> + 1`), and 8-bit-on-24 (`default_bpp=32 && XMODE=1`), while keeping a zero-overhead fast path for default `pan=0, zoom=1, y_wrap=true`. `INT_VECTOR` (`+0x04`) accepts 8-bit vectors and Genera's `enable-interrupts` origin write (`0x90000000` → `0x90`), rejecting reserved `0x5F`. `set-fast-page-p` (`400×1` vs `400×401` self-`BITBLT`) runs cleanly without division-by-zero risk.

---

## 6. Phase 4: Symbolics FrameThrower (Photon + AVP)

**Primary Sources (local-only Genera 8.3 tree & completed hardware reference):**
- **[`docs/hardware-reference/07-vme-color-graphics.md`](../hardware-reference/07-vme-color-graphics.md)** (`[DONE]`) — complete register and protocol specification extracted by disassembling all 16 Genera 8.3 FrameThrower `.ibin` drivers + `ifep/i328-framethrower.sync.~1~` via `tools/ivasm/` `unbin` (`17/17` lossless round-trip verified).
- **[`docs/framethrower-architecture-and-pipelines.md`](../framethrower-architecture-and-pipelines.md)** — concise architectural synthesis of the three Photon execution pipelines (DP, ASQ, VDP/BIT), lock-free `*MAIN-QUEUE*`/`*VERTICAL-QUEUE*` ring-buffer handshake, `*UCODE-EXTERNALS*` jump table, `microload-74.ibin` loader bytecodes, and HLE/LLE emulation milestones.
- `genera-original/sys.sct/i-sys/console.lisp` (lines 564–720, `framethrower-ccu-console`)
- `genera-original/sys.sct/color/photon.lisp.~119~` (`photon-fb-mixin`)
- `genera-original/sys.sct/ifep/i328-framethrower.sync.~1~` and `genera-original/sys.sct/color/framethrower/sync/*.lisp*`

### 6.1 Architectural Summary (Verified from Static Disassembly & Primary Hardware Specs)
FrameThrower (internal codename **Iguana**) is a multi-board **slave-only** VMEbus **A32/D32 + BLT** graphics system (1–4 **Photon** boards + optional **AVP** video processor boards; no VME master DMA, no unaligned byte transfers), responding to all 6 A32 Address Modifiers (`AM = 0x09..0x0B, 0x0D..0x0F`) over a dynamic `16..128 MW` (`64..512 MiB`) aperture (`MAIN-CONTROL.SYSTEM-SIZE<7:5>`), addressed via 32-bit VME word addresses (`lsh 2` → byte address; local slot `bit 23 = 1`, `<22:20> = slot 0..7`; global space `<23:20> = 0x7`, where writes broadcast to all `GLOBAL-ACCESS-ENA=1` boards and **Global Reads are byte-lane-sliced** by `COMPONENT<4:3>` across all `GLOBAL-READ-ENA=1` boards). VME interrupts are **RORA** (Release on Register Access, not ROAK): `VMEBUS-INTERRUPT` (`+0x00840100`) asserts IRQ `1..7` whenever `LEVEL<7:5> != 0` and returns `{LEVEL<2:0>, ID<4:0>}` on IACK without auto-clearing.
- **ID-PROM (`+0x00840000`, low byte `<7:0>`)**: Checkwords `0xAA` (`+0`), `0x55` (`+1`), `0x00` (`+30`), `0xFF` (`+31`); 32-bit LE Part Numbers (`+3..+6`): `0x00029B69` (or `0`) = **`PHOTON`**, `0x00029B83` = **`NTSC/PAL-AVP`**, `0x00029B9F` = **`601-AVP`**, `0x00029BA5` = **`UNIVERSAL-AVP`**; 32-bit LE serial number (`+7..+10`): `< 400` ⇒ Rev 1, `>= 400` ⇒ Rev 2.
- **Photon board**: 8 MB VRAM/board (1–4 boards = 8/16/24/32 MB; folded 32-bit or unfolded 8-bit), 8× `L1A3686` Drawing Processors (`MODE-0` DP registers: `PLANE-MASK-0..3`, `DP-ALU-0..3`, `FILL-DATA-A/B-0..3`, 12 component Draw-Data / Increment regs, `DP-CONFIGURATION` with `0x100` for `8-DPS` and `<31:24>` write enables, Fill windows `+0x80000`/`+0x100000`/`+0x180000`; **no VMEbus-initiated RMW on Photon** — VME processes `0..1` apply Plane Mask and Fill write-enables only, `FILL-INVERSE` writes `FILL-DATA-A` on `0` bits and reads `0xFFFFFFFF`, and folded Fill consumes 8 bits/cycle with 4-bit/DP logical plane masks), VRAM Plane (`0x10B`) / Packed / Pixel (`0x104`) / Component (`0x106`/`0x107`) modes (`DISPLAY-MEMORY-MODE-0..7` at `+0x00840200..207`, `#o41001000`), 2× `L1A3707` VDP + 4× Brooktree **`Bt462KG135`** (`Bt461`-compatible) parallel RGBA RAMDACs (`RAMDAC-CONTROL-0..3` at `+0x00840360..363`, `#o41001540..1543`), **32 KW (`32K × 32-bit`) Scratchpad SRAM** (`+0x00800000`), and the **12 MHz ASQ** — combining a **Weitek `XL-8136` PSU**, **Weitek `XL-8137` 32-bit IPU**, and custom **`PHOTON ASQ` ASIC** executing 56-bit horizontal microinstructions from `MICROCODE-BANK-0` (`+0x00880000` `<31:0>`) + `MICROCODE-BANK-1` (`+0x008C0000` `<23:0>`, with per-scanline Sync `EXT1` interrupts), plus an optional **TI `TMS34082`** 64-bit FPU daughterboard running in host-independent mode out of Scratchpad `0x0000` (`FPU-CONTROL.FPU-RESET<20>`, polled via `FPCN` `COINT`, probed via Scratchpad execution in `CHECK-FOR-FPU`).
- **AVP boards**: Full register maps for NTSC/PAL-AVP, 601-AVP, and Universal-AVP are documented in [`docs/hardware-reference/07-vme-color-graphics.md`](../hardware-reference/07-vme-color-graphics.md).

FrameThrower shipped in **three initial milestones (4a–4c)** using native-C Command-Queue HLE for standard Genera 8.3 desktop drawing (while `tools/ivasm/bin/ivasm disasm-asq` separately decodes **100% (`153,198 / 153,198` words, `0` unknown)** of `microload-74.ibin` and `418 / 418` words of `i328-framethrower.sync.~1~`), with **Milestone 4d** ([`docs/designs/framethrower-lle-design.md`](../designs/framethrower-lle-design.md)) adding strict 4-board 56-bit ASQ LLE and optional TI `TMS34082` FPU execution:

### 6.2 Milestone 4a: Static Disassembly `[DONE]` & Direct Console Bring-Up (`framethrower-ccu-console`) `[DONE]`
1. **`[DONE]` Reverse-engineer register map from Genera `.ibin`s**: Completed via `tools/ivasm/` `unbin` (`17/17` lossless round-trip verified across all 16 `.ibin` drivers + `ifep/i328-framethrower.sync.~1~`) and documented in [`docs/hardware-reference/07-vme-color-graphics.md`](../hardware-reference/07-vme-color-graphics.md).
2. **`[DONE]` Implement `emu/src/ft/vme_framethrower.c`**:
   - Photon `ID-PROM` (`+0x00840000`, PN `0x00029B69`, checkwords `0xAA`/`0x55`/`0x00`/`0xFF`) + VME slot probe response.
   - `DISPLAY-MEMORY-MODE-0` (`+0x00840200` / `#o41001000`, `0x10B` = 1-bit `PLANE` mode, as used by `set-framethrower-parameters` in `i-sys/console.lisp:645-691`) and Segment-0 bitplane-0 VRAM, including `sys:bus-write` run-light visibility (`tv:who-line-run-light-loc`) during pre-Color `tv:single-bit-vme-direct-main-screen` boot.
   - `RAMDAC-CONTROL-0..3` (`+0x00840360..363` / `#o41001540..1543`, `PIXEL-READ-MASK = 1`, `CR5 = 0`, 2-entry BOW/brightness palette).
   - Dual-bank `MICROCODE-BANK-0/1` (`+0x00880000`/`+0x008C0000`) and Scratchpad (`+0x00800000`) backing so `i328-kernel.fep` loads `i328-framethrower.sync.~1~` (`Sony 1280×1024 CADBuffer`) from `labl-color-startup-dpn` cleanly. Zero ASQ or AVP logic is needed for Milestone 4a.

### 6.3 Milestone 4b: Genera Color System Direct-Drawing Mode (`remote-drawing-enabled = nil`) `[DONE]`
- Supports both **4-board (`:FOUR-BOARD`)** (slots `0..3` = Red/Green/Blue/Alpha, `MAIN-CONTROL.BABY-BACKPLANE = 1`, `4 × 8 MiB = 32 MiB` unified RGBA VRAM, per-board 10-bit RAMDACs, per-board scratchpads/microcode banks, global broadcast at `+0x00700000`, default for secondary `--color framethrower` at `0x20000000`, verified live in Genera 8.3 with `:FOUR-BOARD T :PHOTONS 4`, `CHECK-INTERBOARD-BUS` pass, 32-bit RGB) and **1-board (`:SINGLE-BOARD`)** (slot `0`, 8 MiB VRAM, 8bpp unfolded / 32bpp folded, default for `--color-primary` CCU console).
- Implements `MODE-0` DP & Fill registers (`PLANE-MASK-0..3`, `DP-ALU-0..3`, `FILL-DATA-A/B-0..3`, `DP-CONFIGURATION`, Fill windows `+0x80000`/`+0x100000`/`+0x180000`), full per-board `RAMDAC-CONTROL-0..3` (1024-entry primary + 256-entry alt + 32-entry overlay LUTs), and vertical-sync status/interrupts.
- **Required ASQ Handshake & 10-Word BIT Scanout**: Even with `remote-drawing-enabled = nil`, `:setup-hardware` executes `INITIALIZE-FRAMEBUFFER` (`WRITE-NEW-BIT` + `START-SYNC` + `ENSURE-SYNC-VIDEO-CLOCKS` + `CHECK-INTERBOARD-BUS` on 4-board systems), where `START-SYNC` enqueues 2-word `*SYNC-INTR-INIT` (opcode `3`) and `ENSURE-SYNC-VIDEO-CLOCKS` spins polling **`VIDEO-CONFIGURATION` (`+0x00840380`) bit 14 (`SOFT-SPARE`, mask `0x4000`) until it reads `0`**. Implemented:
  - Executive, sync, and interboard `*MAIN-QUEUE*` (`0x2000..0x401B`, consumer `*FRAME-POINTER*` at `0x403D`) dispatch: `1` (`*EXECUTE-WAIT`), `2` (`*EXECUTE-INDIRECT`, wrap to `0x2000`), `3` (`*SYNC-INTR-INIT`, clearing `VIDEO-CONFIGURATION` bit 14 `SOFT-SPARE`), `4..6` (authentic P3 `*INTERBOARD-TEST*` for `CHECK-INTERBOARD-BUS`), and `7`/`8` (`*WAIT-FOR-VERTICAL-RISING-EDGE` / `*WAIT-FOR-VERTICAL-ON`).
  - **10-word BIT `VIDEO-BLOCK` scanout** walking `*BIT-QUEUE*` (`0x1000..0x17FF`, headed by `*BIT-FRAME-POINTER*` at `0x403F`) to decode height, width, `ENCODE-MAP-MODE` (32/16/8/1-bit + alt/overlay maps), scanout base, and overlay offsets.

### 6.4 Milestone 4c: Command-Queue HLE Acceleration `[DONE]` & Milestone 4d: Strict 4-Board ASQ LLE `[PROPOSED]`
- **Milestone 4c — Shipped 41-Opcode Command-Queue HLE (`[DONE]`)**: Verified against decoded ASQ microcode (`ivasm disasm-asq`, [`docs/hardware-reference/07-vme-color-graphics.md`](../hardware-reference/07-vme-color-graphics.md) §8.4), `emu/src/ft/vme_framethrower.c` accelerates the hot desktop subset at native C speed:
  - Accepts per-board microcode downloads into `MICROCODE-BANK-0/1` without faulting.
  - When Genera atomically (`SYS:WITHOUT-ABORTS`) overwrites `[QFP+0]` (locally or via global broadcast `+0x00700000`) with a 32-bit opcode followed by args and a trailing `*EXECUTE-WAIT` (`1`), executes the command natively in C on Photon VRAM and advances `*FRAME-POINTER*` (`0x403D`).
  - **41 hot opcodes implemented** (`1..20`, `251..267`, `275..278`, including authentic P3 `INTERBOARD-TEST*` opcodes `4..6` and 11-word `INTERBOARD-MOVE` opcode `14`), covering `photon-fb-mixin` accelerated drawing (`remote-drawing-enabled = t`) across both 1-board and 4-board systems. Retained as the default path for unmodified stock microcode under `--framethrower-mode auto`.
- **Milestone 4d — Full 56-Bit ASQ LLE, ABI v6 & Optional TI `TMS34082` FPU (`[PROPOSED]`, [`docs/designs/framethrower-lle-design.md`](../designs/framethrower-lle-design.md))**:
  - **Phase 1**: Refactors FrameThrower onto hardware-true per-board planar VRAM (8 MiB/board) and per-board 8× `L1A3686` DPs, implements deterministic single-threaded 56-bit ASQ LLE (`XL-8136` + `XL-8137` + `PHOTON ASQ` ASIC + P3 FIFOs + per-scanline sync `EXT1`, unlocking all 289 stock opcodes, all 248 `PHOTON-DIAGNOSTICS:*` tests, and custom microcode under `--framethrower-mode lle` or automatic checksum switchover in `auto`), bumps `IvoryCoreApi` to **ABI v6** (`FrameThrowerConfig`, `VmeDeviceOps.peek`/`.on_rebind`, pre-unload `ft_ctx_version`/`ft_ctx_size` validation), upgrades snapshots to tagged `VFT0` v3 (with read-only v2 upgrader), and integrates FrameThrower bulk pages into `IvoryCheckpoint` (`Ctrl+F5`) COW rewind.
  - **Phase 2**: Adds opt-in (`--framethrower-fpu`, off by default) **TI `TMS34082`** FPU daughterboard execution out of Scratchpad `0x0000` for `microload-74.ibin` `[76..95]` and FPU-accelerated 3D transforms.
- **AVP (Optional)**: Stub AVP ID-PROM (`0x00029B83` / `0x00029B9F` / `0x00029BA5`) + `SYNC-SEQUENCER-BANK-0/1` + `AVP-CONTROL` if video/genlock diagnostics are desired.

---

## 7. Verification & Acceptance Criteria

### 7.1 Automated Unit Tests (`emu/tests/test_vme_color.c`)
- **VMEbus**: Direct window `0xC0000000..0xFFFFFFFF` address calculation, all 4 shuffle modes, polled 8/16/32-bit reads & writes, unmapped address VME-BERR latching in `vic-bus-error-status`.
- **Univision**: Board ID `#xC000` probe, `0x59595959` byte-mask test, plane-mask write gating, Bt458 floating-high `0xF01` (`#o7401`) `ramdac-type` probe, `:triple` green-Bt458 8-bit RGB LUT ownership, `rmask` + `cmd[6] == 0 → ovl[0]` opaque overlay compositing, `+0x226` `POLL = 1` zero-GP Milestone 3a path, per-buffer shuffles (`:byte` 8 bpp / `:none` 32 bpp / `:bit` overlays), and Milestone 3b 82786 GP command-list execution (`DEFINE_BITMAP`, `DRAW_RECTANGLE`, `DRAW_LINE`, `BITBLT_WITHIN_BITMAP`, `BITBLT_BETWEEN_BITMAPS`, custom halt opcodes `#xFF`/`#xFE`).
- **FrameThrower**: 1-board & 4-board ID-PROM probe (`BABY-BACKPLANE` 0 vs 1), per-board RAMDAC indirect palette writes (`#o41001540`), plane-mode register (`#o41001000`), loading `i328-framethrower.sync.~1~` into dual microcode banks, global broadcast (`+0x00700000`), P3 `INTERBOARD-TEST*` (`4..6`) and 11-word `INTERBOARD-MOVE` (`14`), 1-bit / 8-bit / 32-bit RGBA scanout, and v2 sparse 1-board (8 MiB) & 4-board (32 MiB) `VME0` snapshot round-trip.

### 7.2 End-to-End Genera 8.3 Verification
1. **Univision E2E**:
   - Boot Genera 8.3 with `--color univision`.
   - Evaluate `(color:find-univision-controllers)` → detects `(:univision #x90000000 nil)`.
   - Create an 8-bit and 32-bit color screen (`color:make-color-screen`), draw primitives and windows, verify via `color-dump` and interactive SDL3 Color window.
   - Test both `remote-drawing-enabled = nil` (CPU direct) and `t` (82786 GP accelerated).
2. **FrameThrower E2E**:
   - **Dual-head 4-board (`--color framethrower`)**: Verify Genera 8.3 detects `:FOUR-BOARD T :PHOTONS 4`, passes `CHECK-INTERBOARD-BUS`, and renders 32-bit RGB windows on the secondary Color window.
   - **Primary CCU 1-board (`--color framethrower --color-primary`)**: With `i328-framethrower.sync.~1~` installed on FEP disk (`labl-color-startup-dpn`), cold-boot with either stock `fep330/rom.dump` or clean-room `prom/build/custom-rom.dump` (SLB switchpack `0x17`, auto-populated NVRAM checksum `0xED`, and `VMA-BOOT-COLOR-STARTUP-DPN` `0xF8000F37`), verify IFEP initializes the Sony 1280×1024 display and renders the cold-load stream with SLB input on I/O Board 0 Ch.A, then verify Genera 8.3 boots onto 1-bit `framethrower-ccu-console` (`tv:single-bit-vme-direct-main-screen`) and upgrades on Color System load to 8-bit `color:photon-fb-screen` + `color:color-who-line-screen` with working software XOR mouse cursor and `color-dump` output.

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
| `emu/include/ivory_hw.h` | Done | Merlin-II VME/VIC068 register offsets, Univision & FrameThrower hardware constants |
| `emu/include/ivory_emu.h` | Done | `VmeBus *vme` in `MerlinBoard` (using 1 `_reserved` slot), `VmeDisplayInfo` |
| `emu/include/ivory_core_api.h` | Done | Bump `IVORY_CORE_ABI_VERSION` to `5U`, add VME attach & color scanout API |
| `emu/src/vme/vme_bus.c` | Done | Merlin-II VMEbus bridge (direct window, polled access, shuffle, VIC068 BERR/IRQ) |
| `emu/src/vme/vme_univision.c` | Done | Univision UDC-3400 (registers, 3× Bt458 RAMDACs, overlays, Intel 82786 GP + DP engine) |
| `emu/src/ft/vme_framethrower.c` | Done | Symbolics FrameThrower (1-board 8 MiB / 4-board 32 MiB Photon Rev 2, per-board RAMDACs/scratchpads/microcode, global broadcast, BIT scanout, 41-opcode HLE incl. P3 interboard ops, v2 snapshots) |
| `emu/src/merlin/merlin.c`, `mem.c`, `console_hw.c`, `nvram_mk48t02.c` | Done | Route VIC068 polled registers and `PMA >= 0xC0000000` direct VME window to `vme_bus.c`; CCU SLB switchpack (`0x17`/`0x06`) & MK48T02 Bank 0 FEP options checksum (`0xFF`/`0xED`) |
| `emu/src/ui/sdl_console.c`, `ui_workbench.c`, `main.c`, `emu_script.c` | Done | Multi-head SDL3 color display window, `microui` color selector & `FT: Auto (4B/1B)` / `4 Boards` / `1 Board` toggle, `--color univision\|framethrower[:base][:1b\|:4b]`, `--framethrower-boards`, `--color-primary` CCU mode |
| `prom/src/fepfs-boot.lisp` | Done | Copy disk label word 55 (`labl-color-startup-dpn`) into `VMA-BOOT-COLOR-STARTUP-DPN` (`0xF8000F37`) with `(unit << 27)` for direct FrameThrower CCU boot |
| `emu/src/shell/debug_ctl.c`, `bug_report.c`, `snapshot.c` | Done | `color-dump`, live `hw`/`status`/`vme-list` color telemetry, `color-screen.ppm` in Bug Dumps, `VME0` snapshot chunks |
| `emu/tests/test_vme_color.c`, `test_vme_framethrower.c` | Done | Unit tests for Univision 3a + 3b and FrameThrower 4a–4c |
| `docs/hardware-reference/07-vme-color-graphics.md` | Done | Register & protocol reference for VMEbus, UDC-3400, and all 16 disassembled FrameThrower `.ibin`s + `.sync` |
