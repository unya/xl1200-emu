---
title: "Release v0.11: Real FrameThrower Microcode Execution & TI TMS34082 FPU"
date: 2026-12-13
summary: "Version 0.11 brings low-level emulation of the Symbolics FrameThrower's 56-bit graphics microcode across 1-board and 4-board setups, adds the optional Texas Instruments TMS34082 floating-point coprocessor, keeps snapshots and Ctrl+F5 rewind in sync with the graphics card, and passes Symbolics' Rev-2 board and FPU diagnostics."
---

**Version `0.11` is out.** Following [`v0.10`'s x86-64 JIT](/news/2026-12-09-x86-64-jit-and-cpu-acceleration/), this release focuses on the Symbolics FrameThrower color graphics system — moving from a high-level command shortcut to actually running the board's own 56-bit microcode and optional floating-point coprocessor.

### Why Low-Level Emulation?

Until now, FrameThrower support worked by intercepting the 41 most common drawing commands in Genera's command queue and executing them directly in C. That was fast and enough to bring up a color Genera 8.3 desktop, but it left out roughly 250 more specialized operations — S-Paint soft-matte compositing, image filters, 3D Z-buffer operations, and Symbolics' own board diagnostics — and meant you could never run modified or custom microcode on the card.

In `v0.11`, the emulator executes the real 56-bit FrameThrower microcode across both 1-board and 4-board setups, modeling each Photon board's sequencer, integer unit, drawing processors, per-board video RAM, interboard bus, and per-scanline sync interrupts independently.

### How It Works Out of the Box

You do not lose the speed of the fast path for everyday desktop work:

- **Default (`--framethrower-mode auto`)**: When Genera loads unmodified stock microcode, the emulator verifies its checksum and stays on the fast 41-opcode C path automatically. If you upload patched or custom microcode, it detects the change on reset and switches straight into low-level execution.
- **Full microcode execution (`--framethrower-mode lle`)**: Forces every command — all 289 stock operations, S-Graphics routines, and hardware diagnostics — through the emulated board microcode.
- **Optional floating-point coprocessor (`--framethrower-fpu`)**: Attaches the card's 3D floating-point coprocessor (off by default, matching a stock board without the FPU option).
- **Writing hardware-transferable microcode (`--framethrower-strict`)**: Turns on pipeline and timing hazard checks (read FIFO latency, branch delay slots, preemption limits) so custom microcode written in the emulator has a real shot at running unmodified on physical Photon Rev 2 silicon.

Snapshots, `Ctrl+F5` time-travel rewind, `Bug Dump` diagnostics, and live `debug_ctl` inspection (`ft status`, `ft regs`, `ft disasm`, `ft step`, `ft bp`, `ft hazards`) all cover the FrameThrower state now, so rewinding mid-session no longer desynchronizes the graphics card from Genera.

### A Hardware Surprise: TI `TMS34082`, Not Weitek `XL-3132`

Just before implementation started, primary FrameThrower/Iguana design docs and schematics surfaced and cleared up an assumption from earlier research. Based on the Weitek `XL-8136`/`XL-8137` sequencer chips on the board, we had assumed the optional FPU was a Weitek `XL-3132`.

The schematics told a different story: the real optional FPU is a **Texas Instruments `TMS34082`** 64-bit floating-point graphics processor running out of the board's shared scratchpad memory. We added a `TMS34082` disassembler to `tools/ivasm/` (decoding all 20 FPU microcode records in `microload-74.ibin`), corrected the hardware docs — including an errata box on the [`v0.9` announcement](/news/2026-12-06-v0-9-framethrower-genera-pv-layered-installer-asq-disasm/) — and implemented the `TMS34082` engine so Genera's `CHECK-FOR-FPU` probe and all 9 of Symbolics' FPU self-tests pass.

### Verification & Practical Speed

Low-level emulation only helps if it is both accurate and usable day to day:

- **Hardware self-tests**: All **86** standalone Rev-2 `PHOTON-DIAGNOSTICS` tests and all **9** `PHOTON-FPU` tests pass with zero errors, and the 39 non-VSYNC drawing commands match the fast C path bit-for-bit.
- **Live Genera 8.3**: Boots and runs color demos end to end in pure low-level mode (`0` commands handled by the high-level shortcut), with `CHECK-FOR-FPU` detecting the optional `TMS34082`.
- **Responsive in practice**: Two rounds of profiling and optimization eliminated idle CPU burn (idle boards park automatically instead of spinning), pushed 4-board 1280×1024 display scanout under 1 ms per frame (over 1,100 fps), kept active 53.6 kHz sync interrupts at over 40× realtime, and roughly doubled active 4-board drawing and FPU throughput compared to the initial implementation.
- **Cross-platform**: All 23 unit suites (including the new FrameThrower ASQ/FPU suite) pass on Linux (GCC and Clang), Windows (MinGW-w64 + Wine), and macOS, with unpack-and-run bundles for Linux, Windows, and macOS attached to the GitHub release.

For the full hardware architecture, pipeline diagrams, CLI flags, and benchmark numbers, see the [FrameThrower LLE Design](/docs/designs/framethrower-lle-design/) and [Peripherals & Backends](/docs/emulator/peripherals-and-backends/).
