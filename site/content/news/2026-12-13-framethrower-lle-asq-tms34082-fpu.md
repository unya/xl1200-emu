---
title: "Release v0.12: FrameThrower Microcode & FPU JIT — Faster Than Real 12 MHz Silicon"
date: 2026-12-13
commit: "abbd112e685e42ac4878c0dbd1b654e2f77f1b29"
summary: "Version 0.12 accelerates Symbolics FrameThrower low-level microcode and Texas Instruments TMS34082 FPU execution past real 12 MHz 4-board hardware using native planar VRAM, AVX2 drawing-processor kernels, opportunistic 4-board lockstep, and strict-W^X x86-64 JIT compilers with runtime-gated AVX-512VL."
---

**Version `0.12` is out**, building directly on [`v0.11`'s FrameThrower low-level emulation](/docs/designs/framethrower-lle-design/) (real 56-bit Photon microcode execution and the optional Texas Instruments `TMS34082` floating-point coprocessor).

### Why `v0.12` Followed So Quickly

In `v0.11`, running FrameThrower's real 56-bit microcode worked end-to-end — passing all 86 Rev-2 board diagnostics, all 9 FPU self-tests, and live Genera 8.3 color demos — and 1-board drawing already ran at 2.6× real 12 MHz hardware.

The catch was **4-board color mode** (`:FOUR-BOARD`), where four independent Photon boards run side by side (Red, Green, Blue, and Alpha). Stepping four boards sequentially in C put active 4-board drawing at **0.67× real 12 MHz silicon**, and interboard transfers (`INTERBOARD-MOVE`) at **0.43× real silicon**. That was fine for testing, but slower than a real card when running S-Graphics or custom microcode.

In `v0.12`, **every FrameThrower low-level workload now runs faster than physical 12 MHz Photon Rev 2 hardware** — including 4-board interboard transfers — without giving up cycle accuracy, hardware hazard checking, or custom microcode compatibility.

### What Made It Fast

Three profiling-driven waves attacked the exact bottlenecks shown by Linux `perf`, without adding shortcuts that only work on stock Genera commands:

1. **Matching the hardware's planar VRAM layout**: Previously, video RAM was stored as chunky bytes so display scanout was simple, forcing eight 8×8 bit-matrix transposes on every drawing-processor read-modify-write. Switching active low-level VRAM to the same 8-plane planar word layout used by the real `L1A3686` drawing chips turns a 32-pixel, 8-plane word into a single 32-byte AVX2 vector, cutting drawing-processor time by roughly an order of magnitude while transposing only dirty rows on display scanout (now ~3,000 fps for 4-board 1280×1024).
2. **Strict-W^X x86-64 JITs for both the 56-bit ASQ and the `TMS34082` FPU**: Once planar VRAM cleared the pixel bottleneck, over 70% of drawing time and 94% of FPU time sat inside interpreter fetch-decode loops. Both the 56-bit Weitek `XL-8136`/`XL-8137` sequencer and the 32-bit `TMS34082` FPU now demand-compile hot loops into strict-W^X x86-64 machine code (zero `RWX` mappings on Linux or Windows) with exact bailouts for interrupts, hazards, and IEEE corner cases, plus opportunistic 4-board lockstep that shares control flow whenever all four boards agree and splits automatically on per-board divergence.
3. **Runtime-gated `AVX-512VL` inside the JITs**: Earlier in `v0.10`, we retired compiled AVX-512 leaf functions from the main Ivory CPU because calling across compilation units cost more than it saved. Inside a JIT, the math flips: emitting 256-bit EVEX instructions directly into the compiled slab at runtime (when the host CPU and OS support `AVX-512VL`) maps straight onto FrameThrower's silicon — fusing masked 8-plane VRAM writes and arbitrary 3-input drawing-processor boolean ops into single `vpternlogd` instructions, collapsing 64→32 funnel shifts into `vpshldvd`, and holding all 22 `TMS34082` floating-point registers in volatile XMM registers on both Linux and Windows with zero prologue saves.

### Measured Speedups (`v0.11` → `v0.12`, Ryzen 9 7940HS)

| Workload | `v0.11` | `v0.12` | Speedup | vs. Real 12 MHz Silicon |
|---|---:|---:|---:|---:|
| **1-board active draw** | 31.3 Mcyc/s | **131.4 Mcyc/s** | **4.2×** | **10.9× faster** |
| **4-board active draw** (warm) | 8.0 Mcyc/s/board | **32.1 Mcyc/s/board** | **4.0×** | **2.7× faster** |
| **4-board draw + interboard move** | 5.2 Mcyc/s/board | **18.2 Mcyc/s/board** | **3.5×** | **1.5× faster** |
| **`TMS34082` FPU routine** (8×8 tile) | 77.8 µs/call | **7.1 µs/call** | **11.4×** | *(5.1 µs on 20×20 tiles)* |
| **4-board 1280×1024 scanout** | 0.86 ms/frame | **0.33 ms/frame** | **2.6×** | *(~3,000 fps)* |

### Nothing Changes If You Don't Have AVX-512 (or x86-64)

Every compiled object in the emulator (outside the isolated AVX2 leaf units) stays pure baseline x86-64, so there is zero risk of illegal instructions on older Intel/AMD chips or Intel Macs. Hosts without `AVX-512VL` automatically run the baseline x86-64 JIT, and Apple Silicon / portable builds benefit from the planar VRAM layout, 4-board lockstep, and decoded FPU fast path automatically.

### Same Foundation From `v0.11`

Everything introduced earlier today in `v0.11` remains in place and verified across all three runtime tiers (`AVX-512VL` JIT, baseline JIT, and C interpreter):

- **Default (`--framethrower-mode auto`)** keeps unmodified stock Genera microcode on the 41-opcode C path and switches automatically into full low-level execution when patched or custom microcode is uploaded; **`--framethrower-mode lle`** runs all 289 stock operations and S-Graphics routines through the emulated microcode.
- **Optional `--framethrower-fpu`** attaches the Texas Instruments `TMS34082` coprocessor (passing `CHECK-FOR-FPU` and all 9 `PHOTON-FPU` self-tests); **`--framethrower-strict`** checks hardware pipeline and timing hazards for homebrew microcode targeting real Photon Rev 2 cards.
- **Full state & debugging coverage**: `VFT0` v3 snapshots, `Ctrl+F5` COW rewind, `Bug Dump` diagnostics, `debug_ctl ft` live inspection, and 23 passing unit suites across Linux (GCC & Clang), Windows (MinGW-w64 + Wine), and macOS (`arm64` & `x86_64`).

For technical architecture, pipeline diagrams, and CLI options, see the [FrameThrower LLE Design](/docs/designs/framethrower-lle-design/) and [Peripherals & Backends](/docs/emulator/peripherals-and-backends/).
