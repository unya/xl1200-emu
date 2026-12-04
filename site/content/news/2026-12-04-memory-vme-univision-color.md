---
title: "Sparse Expansion RAM (16–776 MW), Merlin-II VMEbus Bridge, Univision UDC-3400 Color & IVPV Idle Yield"
date: 2026-12-04
summary: "Four follow-up milestones in the C11 XL1200 emulator: Merlin-II expansion memory banks up to 776 MW, a shared VIC068 VMEbus bridge (Core ABI v5), the Univision UDC-3400 color board with dual-head SDL3 mouse/keyboard support, and the Wave 1B IVPV idle-yield card."
---

Following the XL1200 hardware alignment pass, we landed four architectural milestones in the from-scratch C11 emulator (`emu/`): sparse Merlin-II expansion memory, a shared VMEbus/VIC068 bridge (`IVORY_CORE_ABI_VERSION = 5U`), the Univision UDC-3400 color graphics board with a dual-head SDL3 display, and the Wave 1B `IVPV` idle-yield card. All frozen hot-reload struct sizes remain unchanged (`sizeof(IvoryCpu) == 4096`, `sizeof(IvoryMem) == 32768`, `sizeof(MerlinBoard) == 278528`) with zero writable `.data`/`.bss` in `libivory_core.so`.

### Sparse Expansion Memory (`16–776 MW`, `.snap` v2 `EBNK`)

- **Merlin-II Expansion Boards `#0`–`#2`**: Main motherboard RAM (`Bank 0`) keeps the hardware-accurate `8 MW` (`0x00000000..0x007FFFFF`) ceiling expected by genuine IFEP probes, while configurations above `8 MW` (`12..776 MW` via `--ram-mw`, `:ram-mw`, or Machine Setup presets) populate Expansion Memory Boards `#0`–`#2` at `0x10000000`, `0x20000000`, and `0x30000000` in 4 MW steps.
- **Demand-Zero Backing & ECO Synthesis**: Memory banks use sparse OS allocations (`mmap(MAP_NORESERVE)` + `madvise(MADV_DONTNEED)` on POSIX; `VirtualAlloc` on Windows) so large RAM configurations consume host pages only when touched. The read-only Merlin-II ECO register (`0x0A000008`) automatically synthesizes populated board nibbles (`0xFFF5FFF1` → `0xFFF51111`), and `IvoryDcache` tracks full 24-bit PPNs across all four banks.
- **Multi-Bank COW & Snapshots**: COW checkpoints and sparse `.snap` v2 files (`EBNK` chunk, backward-compatible with v1 snapshots) track dirty pages per bank in `O(touched)` time.

### Merlin-II VMEbus & Cypress VIC068 Bridge (`vme_bus.c`, Core ABI v5)

- **Shared 8-Slot VMEbus Registry**: `MerlinBoard::vme` hosts up to 8 `VmeDeviceOps` cards with 64-bit overlap checking across A32/A24/A16 spaces, explicit rejection of reserved Solstice slave-trigger vector `0x5F`, and `vme_bus_rebind_ops()` for live `libivory_core` hot-reloads.
- **Direct, Polled & Shuffle Paths**: Implements both the direct VME master window (`PMA 0xC0000000..0xFFFFFFFF` using `0x88000040` `A31:30`/ASIZ/FC) and polled transfers (`0x88000080..0x880002FF` plus shuffled data aliases `0x98/0xA8/0xB8_000080`) across all four Merlin-II shuffle modes (`:none`, `:byte`, `:nibble`, `:bit`) and big-endian VME byte-lane placement (`lane 0 = D31:24`).
- **Bus Errors & VME Interrupts**: Unmapped direct and polled probes latch `VIC_BESR_VME_BERR` (`0x20`, write-0-to-clear at `0x8800022E`), while absent Merlin-II Slave Buffer accesses (`0x80000000..0x8003FFFF`) raise `IVORY_ERR_BUS_FAULT`. VME IRQ1–7 aggregate through active-low VIC068 ICR1–7 into `vme_hp`/`vme_lp` with full Merlin-II IACK (`IA=0`, `val=8`) vector readback.

### Univision UDC-3400 Color Board (`vme_univision.c`, Milestone 3a)

- **Register Map & Probing**: Attaches a 16 MiB A32 UDC-3400 board at `0x90000000` (`--vme-univision`, `--univision-size WxH`, `:vme-univision`, or Machine Setup) reporting Board ID `0xC000` at `+0x000000`, 32-bit plane-mask write gating (`+0x00000C`), 8 MiB main framebuffer (`+0x800000`, passing Genera's `0x59595959` valid-byte-mask probe), 2× 256 KiB 1-bpp overlay planes (`+0x100000`/`+0x140000`), and 512 KiB display-list SRAM (`+0x180000`).
- **Three Brooktree Bt458 RAMDACs & Compositor**: Implements Red (`+0x100`), Green (`+0x110`), and Blue (`+0x120`) Bt458 chips with floating-high upper lanes (`0xFFFFFF00 | byte`) so Genera's 32-bit and 16-bit `ramdac-type` probes read `0xF01` (`#o7401`, `:triple`). Scanout renders both 8-bit indexed (`XMODE=1`, Green Bt458 RGB palette + `rmask`) and 24/32-bit truecolor (`XMODE=0`, independent R/G/B LUTs) with Overlay 0/1 compositing and `cmd<6> == 0` opaque overlay fallback (`ovl[0]`).
- **Zero-GP Bring-Up, VSYNC & Tooling**: Intel 82786 status (`+0x226`) reports `POLL = 1` (`0x0080`) for direct CPU drawing before Milestone 3b's 82786 GP command-list interpreter. A 60 Hz timer latches sticky `VBLANK` (`<9>`, write-1-to-clear) and drives VME IRQ4/IACK. `debug_ctl` adds `color-dump <path.ppm>` (P6 RGB24) and live color status in `hw`/`status`.

### Dual-Head SDL3 Display, Mouse & Keyboard (`sdl_console.c`, `ui_workbench.c`)

- **Lazy Secondary Color Window**: When Univision is enabled, `sdl_console.c` manages a secondary resizable SDL3 window (`1280×1024` default, standby charcoal screen when `VIDEO_ENB = 0`, `View -> Color Display` toggle) without touching pure B&W capture dimensions (`1084×840` / `1152×908`) or breaking `sdl_console.o` decoupling from `microui`/`s7`.
- **Authentic Single-SLB Mouse & Keyboard Routing**: Matching Genera 8.3's single `MAIN-MOUSE` model (where `Function-X` or System Menu `"Set Mouse Screen"` switches `tv:mouse-sheet` and Genera renders its own XOR `TV:BLINKER` cursor in VRAM), clicking either the B&W or Color window enters relative mouse capture, routes pure `(xrel, yrel)` deltas and buttons directly into SLB Ch.A without B&W coordinate clamping or a synthetic host cursor, and releases capture on `Right-Ctrl` or focus loss. Keyboard events from both windows route to the same SLB keyboard pipeline; closing the Color window hides it rather than exiting the emulator.

### `IVPV` Paravirtual Idle Yield (`vme_ivpv.c`, Wave 1B)

- **Zero-Inner-Loop-Cost Guest Yield**: Attaches the 1 KiB A32 `IVPV` Wave 1B card at `0x10000000` (`--vme-ivpv`, `:vme-ivpv`, or Machine Setup) exposing `PV_REG_MAGIC` (`0x49565056`), `PV_REG_VERSION`, `PV_REG_FEATURES`, `PV_REG_IDLE_YIELD` (`+0x40`, clamped `[1, 100000]` µs), and `PV_REG_IDLE_COUNT` (`+0x44`).
- **Host Sleep Integration**: Writing `PV_REG_IDLE_YIELD` sets `board->pv_idle_yield_us`, breaking out of `ivory_cpu_run()` cleanly at outer slice boundaries with zero inner-dispatch overhead. In realtime mode, `main.c` sleeps up to `min(req_us, merlin_us_until_next_timer_irq, 10000)` µs on its wake condvar (waking immediately on SDL, IPC, serial, or network events) and pumps the realtime clock.

### Verification

- **Linux (`make -C emu clean all test test-e2e`)**: `18/18` unit suites passed (`0` skipped), including new `test_vme_bus` and `test_vme_color`, plus `6/6` puppet E2E checks.
- **Authentic FEP 3.30 E2E with VME Cards & Expansion RAM**: `./emu/build/ivory-xl1200 --headless --no-debug-sock --rom ivory-fep-roms/fep330/rom.dump --vme-univision --vme-ivpv --ram-mw 16 --script emu/tests/e2e_suite.scm` passed `5/5` s7 E2E checks.
- **Windows MinGW-w64 + Wine (`TARGET_OS=windows all test-win`)**: `18/18` Windows `.exe` suites passed under Wine (`0` skipped).
- **ELF/ABI Hygiene**: `0` bytes in `.data`/`.bss` across `emu/build/obj/core/*.o`; `libivory_core.so` exports only `ivory_core_get_api` and links only `libc`/`libm`; `sdl_console.o` has zero `microui`/`ui_workbench`/`s7` imports; `emu/include/ivory_hw.h` and `docs/hardware-reference/ivory_hw.h` are byte-identical.
