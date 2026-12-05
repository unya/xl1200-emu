# Changelog

All notable changes to the Symbolics XL1200 / Ivory hardware emulator are documented in this file.

## [v0.2] — 2026-12-05

### CPU, ALU, Arithmetic & Disassembler Parity
- **TCP/IP Checksum Fix (Issue #13, reported by Derrell Piper / `ddp`)**: Implemented `%%ALU-ENABLE-LOAD-CIN` directly in `%REGISTER-ALU-AND-ROTATE-CONTROL` (`#o0013` bit 10) across `OP_ALU` and `OP_BLOCK_0..3_READ_{ALU,TEST}`, fixing Genera 8.3 Rev 4 RFC 1071 IPv4/TCP checksums (`TCP::BLOCK-CHECKSUM`).
- **Full C & Zen 4 ASM Arithmetic Audit**: Unified `OP_ALU` and `OP_BLOCK_0..3_READ_{ALU,TEST}` through shared helpers; fixed swapped `OP_BLOCK_n_READ_ALU` operands, condition-exception trap vectors (`#o4160..#o4163`), `BYTE`-class `DPB` wrapping mask, `%ALU-CONDITION-EQ` tag checks, `OP_LOOP_DECREMENT_TOS` / `OP_LOOP_INCREMENT_TOS_LESS_THAN` trap continuation and `immed10 == 0` self-loop, `OP_DIVIDE_BIGNUM_STEP` overflow trap (`0x07FB`), `OP_P_DPB`/`OP_P_TAG_DPB` fixnum checks, and quiet-NaN handling in `fpa_w3x64.c`.
- **Disassembler Signedness Sync**: Synchronized immediate signedness display for 10 opcodes in lockstep across `emu/src/ivory_disasm.c` and `tools/ivasm/`.
- **XL1200 Hardware Alignment**: Aligned Ivory CPU/FPA, Merlin-II I/O, Boot PROM, `ivasm`, and hardware docs against verified XL1200 hardware.

### Hardware, VMEbus, Color Graphics, Memory & Audio
- **Sparse RAM Expansion**: Demand-zero RAM backing (`mmap(MAP_NORESERVE)` / `VirtualAlloc`) supporting authentic 8 MW Bank 0 plus Merlin-II Expansion Boards `#0`–`#2` (`0x10/0x20/0x30_000000`, up to `776 MW`), automatic RO ECO synthesis, sparse `.snap` v2 (`EBNK`), and O(touched) multi-bank COW checkpoints.
- **Shared Merlin-II VMEbus & Cypress VIC068 Bridge (Core ABI v5)**: 8-slot `VmeDeviceOps` registry (`vme_bus.c`), direct & polled VME windows with all 4 shuffle modes, `VIC_BESR_VME_BERR`, IRQ/IACK, hot-reload `vme_bus_rebind_ops()`, `vme-list` IPC, and `VME0` snapshots.
- **Univision UDC-3400 Color Board (`vme_univision.c`)**: 3× Bt458 RAMDACs (8/24/32-bit + overlays), full Intel 82786 GP command-list interpreter & DP pan/zoom/wraparound, 60 Hz VBLANK/IRQ/IACK, and dual-head SDL3 console + mouse/keyboard.
- **Authentic XL1200 Console Beeper (`sdl_audio.c`)**: `VIDEO_CTRL<3:4>` + inverted SLB `0x92` attenuation via SDL3 48 kHz audio streams plus virtual-clock `.wav` sidecar for `.y4m` recordings.
- **Paravirtual Idle Yield (`IVPV` + `XL1200-EMU`)**: VME A32 `0x10000000` idle-yield card (`vme_ivpv.c`) paired with the MIT-licensed Genera 8.3 `XL1200-EMU` system (`lisp/xl1200-emu/`).
- **SCSI & Media Tooling**: Added `.CUE`/`.BIN` CD-ROM support to `scsi_wd33c93.c`; added `--text` LispM conversion, `--create-dist-tape` (`EMBEDDED-LENGTH-STREAM VERSION 1`), and `--wrap-simh-tap` to `ivory-fep-convert`; added `scripts/build-xl1200-patch-tape.sh`.

### Automation, Networking & Portability
- **`s7` Scheme Genera 8.3 Auto-Installer**: Added `SERIAL_MODE_SCRIPT` (`--serial-b script`) and `s7` expect/input/SCSI primitives (`emu/wait-serial-text`, `emu/chord`, `emu/attach-{cdrom,disk}`, etc.), plus parameterized `scripts/genera-autoinstall.scm` and `scripts/run-genera-autoinstall.sh` (with `--record-y4m` / `--record-fps` video capture).
- **Dual-Node L2 Networking**: Added `scripts/xl1200-net-bridge.sh` (isolated `br-xl1200` + `tap-xl0`/`tap-xl1`), fixed `IVPV`/hardware idle-yield wakeup on TAP `POLLIN` and `<60 B` TAP RX zero-padding, and verified two live Genera 8.3 XL1200 instances speaking IPv4/ICMP/TCP (`0x0800`/`0x0806`), Chaosnet (`0x0804`), and DECnet Phase IV (`0x6003` NSP).
- **macOS Portability Fixes (Issue #13)**: Added `_DARWIN_C_SOURCE`, `pthread_cond_timedwait_relative_np`, `_NSGetExecutablePath`, `<netinet/in.h>` / `INADDR_LOOPBACK`, Clang `-flto` detection (`CC_IS_CLANG`), and explicit `pkg-config --exists slirp` detection.
- **`tools/ivasm/` & Docs**: Expanded `.IBIN` FASL codec & `unbin` CLI, added `--forms`/`--disasm-only`/`--summary`/`--fn` views, published Hardware Reference Vol. 7 (`07-vme-color-graphics.md`) and FrameThrower pipeline docs, and added a News section + top-level `Makefile` to the Hugo site.

## [v0.1] — Initial Public Baseline
- C11 XL1200 hardware emulator (`libivory_core`, 3-tier `portable`/`avx512_c`/`avx512` Zen 4 ASM), SDL3 + `microui` workbench, `s7` Scheme configuration, symbolic debugger/profiler (`ivory_disasm.c`, `ivory_sym_walk.c`, `Bug Dump`), clean-room open-source Boot PROM v1.1 (`prom/`), portable ANSI CL assembler (`tools/ivasm/`), Linux & MinGW-w64/Wine builds, and Hugo documentation site.
