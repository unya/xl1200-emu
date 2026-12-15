---
trigger: model_decision
description: "Use when modifying, debugging, or testing Symbolics FrameThrower (Photon Rev 2), 56-bit ASQ LLE (XL-8136/XL-8137), TMS34082 FPU, planar DP AVX2 SIMD, strict-W^X x86-64/AVX-512VL ASQ/FPU JITs, VMEbus multi-card hot-reload, or S-Graphics/S-Geometry color behavior."
---

# Symbolics FrameThrower (Photon Rev 2) LLE, FPU, JIT & S-Graphics Invariants

## 1. Hardware Aperture & ASQ Microarchitecture Invariants
- **Mode-0 DP Sub-Aperture (`vme_framethrower.c`)**: When `DISPLAY-MEMORY-MODE-0.FILL-DP-ACCESS` (`0x20`) is set, the board claims the full 512 KW DP register sub-aperture (`seg_w < FT_MODE0_FILL_EXPAND_BASE`, `0x000000..0x07FFFF`). `ft_mode0_dp_read()`/`ft_mode0_dp_write()` must return `0` / no-op for offsets `>= 32` without aliasing DP regs `0..31`, while keeping `IVORY_ERR_BUS_FAULT` on the unused `0x200000..0x6FFFFF` gap (prevents `FEP::VIDEO-MEMORY-DRAW-RECTANGLE` bus errors booting Genera 8.1.1 worlds such as `animation-mac-6-2-color.ilod.1` on `--color-primary` CCU).
- **RAS-WR Fill Write-Mask Latch (`ft_asq_lle.c`, `ft_asq_jit_x64.c`)**: Latch `asq->last_ad_bus_val` **strictly** on `st` paired with `ras-wr` (`!uALT-AD && uMEM/DP == 4`, `ft_asq_uop_latches_ras_dbus()`), never on `[loc-wr]` (`uMISC = 1`). Genera's mouse cursor loop (`opcode 0x0F`, `0x2042→0x2043` / `0x204A→0x204B`) runs `st [ras-wr]` → `[cas-wr]` in `FILL-MASK` mode without `uNO-PREEMPT`; allowing Level-1 `EXT1` Sync ISR `[loc-wr]` writes (`FT_DEV_VIDEO_CONFIG` `0x40380`) to overwrite `last_ad_bus_val` leaks `VIDEO-CONFIG` bits permanently onto VRAM as a 1-pixel horizontal blue cursor trail.
- **No-Sync VRAM Gating (`ft_is_nosync_vram`)**: Return `false` whenever `lle_active && asq_running` (in addition to global/local device space `>= 0x00700000`) so host VME accesses synchronize properly with the active ASQ.

## 2. Multi-Card VMEbus & Live `libivory_core` Hot-Reload Safety
- **Two-Pass VME Rebind (`vme_bus_rebind_ops`)**: Rebind every occupied VME slot's `ops` pointer and IRQ/tick mask in pass 1 **before** invoking any card's `on_rebind` callback in pass 2 (prevents `SIGSEGV` when slot 0 FrameThrower's `ft_on_rebind()` refreshes bus-wide IRQs while sibling slot 1 `IVPV` still holds unloaded `ops`).
- **JIT Stub Destruction on Reload (`ft_on_rebind`)**: Destroy both `card->asq_jit` and every board's `pb->fpu->jit` inside `ft_on_rebind()` (do not merely flush user code) so pre-emitted shared helper stubs re-emit against the newly `dlopen()`'d `libivory_core.so` symbols.

## 3. ISA Isolation, Strict-W^X & Mandatory 3-Way Verification
- **SIMD / EVEX Isolation**: Only `emu/src/ft_dp_simd.c` compiles with `$(V3_TU_FLAGS) -fno-lto` (with `ft_dp_detect_avx2()` baseline-pinned). `emu/src/ft_asq_jit_x64.c` and `emu/src/ft_fpu_jit_x64.inc` stay baseline-compiled and emit 128/256-bit EVEX (`AVX-512VL`/`DQ`/`BW`/`VBMI2`) bytes strictly at runtime into W^X `RX` slabs (`0` live RWX VMAs in `/proc/self/maps`) gated on `CPUID + XGETBV(0) + IVORY_ACCEL`. Keep `ft_fpu_jit_x64.inc` non-FMA (separate `vmul`+`vadd` IEEE rounding).
- **Regression Gate**: Any change to FrameThrower LLE, DP SIMD, FPU, or ASQ/FPU JITs MUST pass `test_framethrower_asq` (`86/86` Rev-2 `PHOTON-DIAGNOSTICS:*`, `39/39` HLE↔LLE lockstep, `test_asq_fill_mask_ras_wr_ext1_preempt`, and 3-way `AVX-512VL` vs. BaseJIT vs. C interpreter bit-exact checks) plus `test_snapshot_reload` (`test_framethrower_abi6_reload_and_ctx_guard`).

## 4. S-Geometry / S-Graphics Dual-Head Constraint
- S-Geometry and the wider S-Graphics suite (`animation-mac-6-2*.ilod`) hardcode `3D::TEMP-SHEET` and `3D::OVERLAY-SHEET` as `ART-1B` for a 1-bit monochrome primary console and expect a separate color monitor for `Output → Shade / Render`. Always test S-Graphics in dual-head mode (monochrome primary + `--color framethrower --framethrower-boards 4 --framethrower-mode lle --framethrower-fpu`), not `--color-primary` CCU.
