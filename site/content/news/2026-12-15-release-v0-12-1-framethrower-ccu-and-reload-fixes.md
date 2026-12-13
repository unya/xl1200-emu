---
title: "Release v0.12.1: FrameThrower CCU Boot & Live Hot-Reload Fixes"
date: 2026-12-15
summary: "Fixes a spurious VME bus error in FrameThrower Mode-0 DP space that halted Genera 8.1.1 worlds when booting with FrameThrower as primary CCU, and fixes live libivory_core hot-reload when the FrameThrower ASQ or FPU JIT is active."
tags: ["release", "framethrower", "bugfix", "hot-reload"]
---

`v0.12.1` is a focused bugfix release addressing two FrameThrower edge cases discovered during live debugging.

### 1. Booting Genera 8.1.1 Worlds on FrameThrower as Primary CCU (`--color-primary`)

When booting `animation-mac-6-2-color.ilod.1` (Genera 8.1.1 with Genera 8.3 Y2K patches) with FrameThrower as the primary CCU console, `SYSTEM-INITIALIZATION-LIST` initializes Color (switching `DISPLAY-MEMORY-MODE-0` from 1-bit `PLANE` `0x10B` to `FILL/DP-ACCESS` `0x120`) and then prints a startup warning (`Warning: DOMINO is not a defined system type`) to `TV:COLD-LOAD-STREAM`. That calls `FEP::VIDEO-MEMORY-DRAW-RECTANGLE` against Segment 0 (`0xC0002B01`, word offset `0x002B01`).

Per the Photon hardware specification, the entire 512 KW Mode-0 DP sub-aperture (`0x000000..0x07FFFF`) is claimed by the board when `FILL/DP-ACCESS` is enabled, and only the `0x200000..0x6FFFFF` gap is unmapped. `v0.12` only accepted offsets `< 64`, asserting a spurious VME bus error (`30000025401`) and halting Lisp into the FEP Debugger in both HLE and LLE modes. Extending `ft_mode0_dp_read()` and `ft_mode0_dp_write()` to cover `0x000000..0x07FFFF` (reading `0` and ignoring writes at offsets `>= 32` without disturbing DP registers `0..31`) lets `animation-mac-6-2-color.ilod.1` boot cleanly to the 1280×1024 8bpp Listener while preserving `BERR` on the unused `0x200000..0x6FFFFF` hole.

### 2. Live `libivory_core` Hot-Reload with Multi-Card VMEbus & Active FrameThrower JITs

During live debugging, calling `reload` on a running FrameThrower + IVPV LLE session uncovered two hot-reload bugs:

1. **Multi-card VMEbus rebind order (`vme_bus_rebind_ops`)**: `vme_bus_rebind_ops()` ran in a single pass, invoking FrameThrower's `ft_on_rebind()` on slot 0 (which refreshes bus-wide VME IRQs) before rebinding slot 1 (`IVPV`), dereferencing `slot[1].ops->pending_irq_mask` inside the already-unloaded `libivory_core.so`. `vme_bus_rebind_ops()` now rebinds all slots' `ops` pointers and masks in pass 1 before calling `on_rebind` hooks in pass 2.
2. **Stale ASQ & FPU JIT helper stubs (`ft_on_rebind`)**: `ft_asq_jit_flush_code()` preserved the pre-emitted shared helper stub region (`0..FT_ASQ_JIT_STUB_BYTES`) whose absolute jump targets pointed into the unloaded previous `libivory_core.so`, and `pb->fpu->jit` stubs were not discarded. `ft_on_rebind()` now destroys both `card->asq_jit` and every board's `pb->fpu->jit` so fresh stubs are lazily emitted against the newly loaded core library.

### Verification

- `23/23` unit test suites and `6/6` Puppet E2E checks passing on Linux (`x86_64`) with new regression tests for Mode-0 DP aperture decode (`test_vme_framethrower`) and live LLE+FPU JIT hot-reload (`test_snapshot_reload`).
- Verified clean FrameThrower LLE + FPU CCU boots to Dynamic Lisp Listener 1 on both `animation-mac-6-2-color.ilod.1` (Genera 8.1.1) and `Genera-8-3-fat-init.ilod.1` (Genera 8.3), plus live `reload` mid-session without crashing.
- `23/23` unit test suites passing on Windows MinGW-w64 + Wine, clean `prom/` and `tools/ivasm/` builds, and Nix release packages bumped to `0.12.1`.
