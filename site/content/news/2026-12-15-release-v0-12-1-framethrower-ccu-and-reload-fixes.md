---
title: "Releases v0.12.1 & v0.12.2: FrameThrower CCU Boot, Live Hot-Reload & LLE Cursor-Trail Fixes"
date: 2026-12-15
commit: "972b29b9288f6696d8b33d93c64a7803f8fe9fc8"
summary: "v0.12.1 fixes FrameThrower Mode-0 DP aperture decode for Genera 8.1.1 CCU boots and multi-card VME/JIT live hot-reload; v0.12.2 fixes a 1-pixel horizontal blue cursor trail in FrameThrower LLE caused by EXT1 Sync ISR local writes clobbering the RAS-WR FILL-MASK latch, and documents S-Geometry/S-Graphics dual-head requirements."
tags: ["release", "framethrower", "bugfix", "hot-reload"]
---

Today ships two focused FrameThrower bugfix releases — **`v0.12.1`** and **`v0.12.2`** — resolving edge cases uncovered during live debugging on Genera 8.1.1 (`animation-mac-6-2-color.ilod.1`) and Genera 8.3.

## v0.12.2 — FrameThrower LLE `EXT1` Cursor-Trail Fix & S-Graphics Dual-Head Docs

### 1. Fixing the 1-Pixel Horizontal Blue Cursor Trail in FrameThrower LLE

Moving the mouse on FrameThrower LLE (`--color-primary --framethrower-mode lle`) occasionally left permanent 1-pixel-tall horizontal blue/cyan dashes aligned to 32-pixel word boundaries (`x = 352`, `x = 512`). Decoding the corrupted pixel masks yielded **`0x084073B0`** and **`0x084053B0`** — exact bit-for-bit values of **`FT_DEV_VIDEO_CONFIG` (`0x40380`)** toggling `DVC OUT CTL<1>` (bit 13) during vertical sync transitions, XORed with the mouse cursor's own DP state (`alu=0x66`, `pmask=0x2AAAAAAF`).

Disassembling Genera's cursor draw/erase loop (`opcode 0x0F`, `0x2042→0x2043` and `0x204A→0x204B`) exposed the exact race:
- Cursor rows use `FILL-MASK` (mode `14`) with `st [ras-wr]` followed by `[cas-wr]` and `uNO-PREEMPT = 0`. On Photon hardware, the VDRAM/DP write-mask latches on the falling edge of RAS during `ras-wr`.
- Both `ft_asq_lle.c` (all three interpreter loops) and `ft_asq_jit_x64.c` previously overwrote `asq->last_ad_bus_val` on **every** `st` instruction, including Level-1 `[loc-wr]` writes (`uMISC = 1`) inside the `EXT1` Sync ISR (`0x6F88..0x6FA4` → sync program `0x7C00..0x7FFF`). Whenever `EXT1` preempted in the 1-cycle window between `st [ras-wr]` and `[cas-wr]` on a sync-program state-transition scanline, `VIDEO-CONFIG` replaced the cursor mask and stayed permanently XORed onto VRAM after the cursor erased itself.

`asq->last_ad_bus_val` latching is now gated strictly to `ras-wr` cycles (`!uALT-AD && uMEM/DP == 4`) across the interpreter and x86-64 JIT, covered by a new 3-way differential regression test (`test_asq_fill_mask_ras_wr_ext1_preempt`) across AVX-512VL JIT, Baseline JIT, and C interpreter.

### 2. Documenting S-Geometry / S-Graphics Dual-Head Behavior

Live verification of S-Geometry 18.5 in `animation-mac-6-2-color.ilod.1` confirmed that S-Geometry hardcodes `3D::TEMP-SHEET` and `3D::OVERLAY-SHEET` as 1-bit `ART-1B` arrays for a monochrome primary console and expects a separate color screen for `Output → Shade / Render`. Running S-Graphics on an 8-bit `--color-primary` CCU console blits raw `ART-1B` bytes onto an `ART-8B` screen array (causing 1:8 horizontal squashing and 7× tiling) and trips `TV:SHEET-GET-LOCK` on `Overlays`. `docs/TROUBLESHOOTING.md` and `docs/emulator/peripherals-and-backends.md` now document using the monochrome console as primary with 4-board FrameThrower LLE as the secondary color monitor.

---

## v0.12.1 — FrameThrower CCU Boot & Live Hot-Reload Fixes

### 1. Booting Genera 8.1.1 Worlds on FrameThrower as Primary CCU (`--color-primary`)

When booting `animation-mac-6-2-color.ilod.1` (Genera 8.1.1 with Genera 8.3 Y2K patches) with FrameThrower as the primary CCU console, `SYSTEM-INITIALIZATION-LIST` initializes Color (switching `DISPLAY-MEMORY-MODE-0` from 1-bit `PLANE` `0x10B` to `FILL/DP-ACCESS` `0x120`) and then prints a startup warning (`Warning: DOMINO is not a defined system type`) to `TV:COLD-LOAD-STREAM`. That calls `FEP::VIDEO-MEMORY-DRAW-RECTANGLE` against Segment 0 (`0xC0002B01`, word offset `0x002B01`).

Per the Photon hardware specification, the entire 512 KW Mode-0 DP sub-aperture (`0x000000..0x07FFFF`) is claimed by the board when `FILL/DP-ACCESS` is enabled, and only the `0x200000..0x6FFFFF` gap is unmapped. `v0.12` only accepted offsets `< 64`, asserting a spurious VME bus error (`30000025401`) and halting Lisp into the FEP Debugger in both HLE and LLE modes. Extending `ft_mode0_dp_read()` and `ft_mode0_dp_write()` to cover `0x000000..0x07FFFF` (reading `0` and ignoring writes at offsets `>= 32` without disturbing DP registers `0..31`) lets `animation-mac-6-2-color.ilod.1` boot cleanly to the 1280×1024 8bpp Listener while preserving `BERR` on the unused `0x200000..0x6FFFFF` hole.

### 2. Live `libivory_core` Hot-Reload with Multi-Card VMEbus & Active FrameThrower JITs

During live debugging, calling `reload` on a running FrameThrower + IVPV LLE session uncovered two hot-reload bugs:

1. **Multi-card VMEbus rebind order (`vme_bus_rebind_ops`)**: `vme_bus_rebind_ops()` ran in a single pass, invoking FrameThrower's `ft_on_rebind()` on slot 0 (which refreshes bus-wide VME IRQs) before rebinding slot 1 (`IVPV`), dereferencing `slot[1].ops->pending_irq_mask` inside the already-unloaded `libivory_core.so`. `vme_bus_rebind_ops()` now rebinds all slots' `ops` pointers and masks in pass 1 before calling `on_rebind` hooks in pass 2.
2. **Stale ASQ & FPU JIT helper stubs (`ft_on_rebind`)**: `ft_asq_jit_flush_code()` preserved the pre-emitted shared helper stub region (`0..FT_ASQ_JIT_STUB_BYTES`) whose absolute jump targets pointed into the unloaded previous `libivory_core.so`, and `pb->fpu->jit` stubs were not discarded. `ft_on_rebind()` now destroys both `card->asq_jit` and every board's `pb->fpu->jit` so fresh stubs are lazily emitted against the newly loaded core library.

### Verification

- `23/23` unit test suites and `6/6` Puppet E2E checks passing on Linux (`x86_64`), including the new Mode-0 DP aperture decode (`test_vme_framethrower`), live LLE+FPU JIT hot-reload (`test_snapshot_reload`), and 3-way `EXT1` + `FILL-MASK` preemption (`test_framethrower_asq`) regression tests.
- `23/23` unit test suites passing on Windows MinGW-w64 + Wine, clean `prom/` and `tools/ivasm/` builds, and Nix release packages bumped to `0.12.2`.
