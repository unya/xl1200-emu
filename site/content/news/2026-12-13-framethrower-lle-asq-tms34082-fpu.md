---
title: "Release v0.11: Full-Fidelity FrameThrower 56-Bit ASQ LLE, TI TMS34082 FPU & ABI v6"
date: 2026-12-13
summary: "Tagged version 0.11 (0.11.0): implemented full-fidelity 1-board and 4-board Symbolics FrameThrower (Photon Rev 2) 56-bit ASQ low-level emulation and the optional Texas Instruments TMS34082 FPU on Core ABI v6 — verified against 86/86 strict zero-error Rev-2 PHOTON-DIAGNOSTICS, 9/9 PHOTON-FPU diagnostics, 39/39 HLE-vs-LLE lockstep opcodes, live Genera 8.3 Color LLE boots, and 23/23 unit suites across Linux, Clang, and Windows/Wine, followed by Wave 1-2 optimizations bringing idle to 44,500x-90,000x realtime and 4-board scanout to 1,159 fps."
---

**Version `0.11` (`v0.11`, package version `0.11.0`) is tagged and ready.** Following the [`v0.10` JIT release](/news/2026-12-09-x86-64-jit-and-cpu-acceleration/), Symbolics FrameThrower emulation has been expanded from the 41-opcode `*MAIN-QUEUE*` HLE fast path to a full-fidelity **56-bit Address Sequencer (ASQ) Low-Level Emulation (LLE)** engine plus the optional **Texas Instruments `TMS34082`** 64-bit Floating-Point Graphics Processor.

### Primary Hardware Spec Reconciliation & `ivasm` Disassemblers

Primary Photon/Iguana hardware design documentation and schematics resolved every remaining architectural question before implementation:

- **Exact 24-bit `MICROCODE-BANK-1<23:0>` encoding & `PHOTON ASQ` ASIC pipelines**: Confirmed `uMEM/DP<5:0>`, `uNO-PREEMPT<6>`, `uPIXEL-PATH<13:7>`, `uPIXEL-PIPE<15:14>`, `uDP-ADDR-GEN<16>`, `uDIFF-ENG<17>`, `uMISC<20:18>`, `uADDR-GEN<21>`, `uALT-AD-BUS-ADDR<23>`, `uCBUS<20:19>` `FPCN` muxing, `#o137` refresh-count reset, dual `CA<31>`-indexed 3-word read FIFOs (`+3` fast / `+4` slow cycles), per-scanline `EXT1` sync interrupts (`Pixel Clock / 4`), and P3 interboard bus handshakes.
- **TI `TMS34082` FPU (not Weitek `XL-3132`)**: Confirmed the optional Photon FPU is a Texas Instruments `TMS34082` running in host-independent mode out of shared 32 KW Scratchpad (`0x0000..0x0FFF`), controlled via `FPU-CONTROL.FPU-RESET<20>` (`+0x403C0`), polled by ASQ via `FPCN` (`cop #xF80000`), and probed by Genera's `CHECK-FOR-FPU` via live Scratchpad execution. Added an errata note to the [`2026-12-06` news post](/news/2026-12-06-v0-9-framethrower-genera-pv-layered-installer-asq-disasm/).
- **`tools/ivasm/` updates**: Updated `xl8000.lisp` with exact Bank 1 fields and added `tms34082.lisp` (100% decode across `7,977` code + `612` data words in `CHECK-FOR-FPU` and all 20 `PHOTON-FPU:*` records `[76..95]`; `28/28` SBCL, `34/34` CLI, `304/304` C↔CL golden tests).

### 56-Bit ASQ LLE, TI `TMS34082` FPU & Core ABI v6

FrameThrower core logic now spans five stateless ISO C11 modules (`vme_framethrower.c`, `ft_hle.c`, `ft_asq_lle.c`, `ft_fpu_34082.c`, `ft_snapshot.c`; `CORE_OBJS = 28`, `0` writable `.data`/`.bss` bytes across `core/*.o`) on **Core ABI v6** (`IVORY_CORE_ABI_VERSION = 6U`, `0` `_reserved` slots carved, frozen `IvoryCpu == 4096U`, `IvoryMem == 32768U`, `MerlinBoard == 278528U`):

- **Default `--framethrower-mode auto` + custom microcode switchover**: Unmodified checksum-matched stock microcode (and all-zero test banks) continues using the 41-opcode HLE (`ft_hle.c`) at native C speed, while modified or custom microcode automatically switches to pure LLE at `ASQ-RESET_N` / `RUN` `0→1` boundaries. `--framethrower-mode lle` forces full LLE for all 289 stock opcodes and S-Graphics, `--framethrower-strict` reports hardware pipeline/timing hazards, and `--framethrower-fpu` enables the opt-in TI `TMS34082` FPU.
- **Independent 1-board and 4-board LLE (`ft_asq_lle.c`)**: Per-board Weitek `XL-8136` PSU (delay slots, `ovneut`/`revneut`, 32-deep stack), `XL-8137` 32-bit IPU (`mul`/`div` `.am`/`.al` steps), `PHOTON ASQ` ASIC, 8× `L1A3686` Drawing Processors over planar 8 MiB/board VRAM, P3 interboard FIFOs + wired-OR handshakes, and per-scanline `EXT1` sync engine.
- **Snapshots, COW rewind & live debug**: Tagged `VFT0` v3 snapshots (with read-only v2 de-interleaving upgrade and Pass-1 dry-run validation), opaque `IvoryCheckpoint` (`Ctrl+F5`) COW rewind bridge, side-effect-free `VmeDeviceOps.peek`, `debug_ctl ft {status|regs|disasm|step|bp|hazards|mode}` commands, and 4-board `Bug Dump` diagnostics.

### Verification & Wave 1–2 Optimization Benchmarks

All **`23/23`** unit suites (adding `test_framethrower_asq`) pass across Linux GCC, Clang 21 (`-Werror`, `ISA_MODE=portable`), and Windows MinGW-w64 + Wine (`0` warnings, `0` skipped), alongside **`6/6`** Puppet E2E checks:

- **`PHOTON-DIAGNOSTICS:*` (Rev 2)**: **`86/86`** strict `err_cnt == 0` pass (including `[246] Pixel-Pipe-Test` via 2-entry circular elastic ring).
- **TI `TMS34082` FPU**: `CHECK-FOR-FPU` + **`9/9`** `PHOTON-FPU:*` + ASQ `Fpu-Routine [86]` pass.
- **HLE ↔ LLE Lockstep & Live Genera 8.3**: **`39/39`** non-VSYNC opcodes bit-exact; **`7/7`** live Genera 8.3 Color LLE checks pass with `hle_cmds = 0`.

Profiling-driven **Wave 1–2 optimizations** (O(1) sync-edge & `PHOTON-MAIN` `bsrstk` / idle-FPU `FT_RUN_IDLE_PARK`, dynamic 4-board P3 burst sizing, dirty-word selective uop decode, branchless 64-bit SWAR 8×8 DP VRAM transpose + full-overwrite read skip, `x_zoom == 1` specialized scanout, branchless `fpu_finalize_status()`, and lazy-gated `DEBUG-MEMORY` tracing) delivered substantial speedups on a Ryzen 9 7940HS (GCC `-O2`):

| Workload | Initial LLE | Wave 1 | Wave 2 | Speedup |
| :--- | ---: | ---: | ---: | ---: |
| **1B / 4B Idle + Sony Sync (1s)** | `3.55×` / `0.83×` rt | `4.20×` / `1.02×` rt | **`90,090×` / `44,520×` rt (`st=2`)** | Idle-parked |
| **1B IFEP Sync Active (1s, 53.6k EXT1/s)** | `0.288 s` (`3.47×`) | `0.0294 s` (`33.96×`) | **`0.0238 s` (`42.09×` rt)** | **12.1×** |
| **1B / 4B Scanout 1280×1024** | `2.15` / `6.86 ms/fr` | `0.51` / `1.02 ms/fr` | **`0.47` / `0.86 ms/fr` (`2109` / `1159 fps`)** | **4.53× / 7.95×** |
| **1B / 4B Active Draw LLE** | `0.393` / `1.605 ms/it` | `0.218` / `0.736 ms/it` | **`0.147` / `0.668 ms/it`** | **2.67× / 2.40×** |
| **4B Draw + IB-Move LLE** | `5.332 ms/it` | `3.567 ms/it` | **`2.814 ms/it`** | **1.89×** |
| **TMS34082 `Fpu-Routine` sel4** | `157.24 µs/call` | `82.02 µs/call` | **`77.81 µs/call`** | **2.02×** |

See [FrameThrower LLE Design](/docs/designs/framethrower-lle-design/) and [Peripherals & Backends](/docs/emulator/peripherals-and-backends/) for architecture details.
