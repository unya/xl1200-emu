# Changelog

All notable changes to the Symbolics XL1200 / Ivory hardware emulator are documented in this file.

## [v0.9] — 2026-12-06

### Genera Paravirtualization (`IVPV` Waves 2–3 & Decoupled `IVFB`)
- **`IVPV` VMEbus Card (`emu/src/vme_ivpv.c`, `emu/src/pv_rpc_host.c`, `emu/include/ivory_pv_host.h`)**: Completed Waves 2 and 3 on VME A32 `0x10000000` (Core ABI v5, zero struct-size changes):
  - **Uncaptured Multi-Head Host Mouse**: Zero-capture cursor tracking across monochrome and color heads with VME ROAK IRQ4 delivery (`VECTOR = 0x5E`, `IPL = 4`).
  - **Bidirectional VMA-Page RPC & External Sidecar Proxy (`--pv-rpc-socket`)**: In-band 4 KiB VMA-page RPC mailbox bridging Genera Lisp evaluation, `compile-load`, and host tools via Unix sockets / Win32 Named Pipes, plus `debug_ctl` IPC commands (`pv-status`, `pv-mouse`, `rpc-ping`, `rpc-eval`, `rpc-compile-load`).
  - **Zero-Copy `HOST:` DMA Filesystem (`--pv-host-dir`)**: Path-jailed host directory bridge (`open`/`read`/`write`/`stat`/`readdir`/`unlink`/`rename`/`mkdir`) over `IVPV` DMA descriptors.
  - **Host Clipboard & Atomic UTC Wall Clock**: SDL3 clipboard exchange and monotonic/UTC wall-clock registers, plus `VME0` snapshot persistence and `test_vme_ivpv` (`6/6`).
- **Decoupled `IVFB` Linear Color Card (`emu/src/vme_ivfb.c`)**: Dedicated multi-head VME A32 `0x14000000` linear framebuffer (`--vme-ivfb`, `--ivfb-heads 1..4`) supporting 8-bpp CLUT and 32-bpp truecolor modes, 32×32 ARGB32 hardware cursor, and multi-head SDL3 windows.
- **MIT `XL1200-EMU` Genera 8.3 System (`lisp/xl1200-emu/`, 10 files, 124 exports)**: Wired 29-bit-fixnum IRQ4 ISR, `:fg 32` screen-switch daemon, `PV-VME-TRANSPORT-AGENT`, `HOST:` `fs:file-access-path` host filesystem driver, `IVFB` screen driver, and Command Processor commands; packaged via `scripts/build-xl1200-patch-tape.sh`.

### Symbolics FrameThrower Color Graphics (Milestones 4a–4c & `--color-primary`)
- **Photon Rev 2 VMEbus Board (`emu/src/vme_framethrower.c`, `emu/include/ivory_framethrower.h`)**: Implemented Milestones 4a–4c on Core ABI v5:
  - **512 MiB Mode Segments & Unfolded 1bpp CCU Primary Console (`--color framethrower --color-primary`)**: Dual-head (sys 8, `0x20000000..0x3FFFFFFF`) and primary CCU (sys 0, `0x00000000..0x1FFFFFFF`) attachment; `--color-primary` binds the `microui` workbench and XL1200 LED bezel to the Color window while keeping Merlin I/O 0 SLB keyboard/mouse/beeper active, booting unmodified IFEP and Genera 8.3 directly onto FrameThrower CCU.
  - **8 MiB VRAM, DP-ALU/Fill, 5-Opcode ASQ Handshake & BIT Scanout**: Full 8/16/32-bpp BIT display scanout (`10`-word Buffer Info Table) and 5-opcode ASQ sync handshake (`microload-74.ibin` / `i328-framethrower.sync`).
  - **`*MAIN-QUEUE*` Command-Queue HLE & Diagnostics**: High-level command queue execution for Genera Color / FrameThrower operations, `microui` color board selector, `color-screen.ppm` inclusion in `Bug Dump` `.zip` archives, `VME0` snapshots, and `test_vme_framethrower` (`4/4`).
- **SDL3 Wayland Fallback & Diagnostics (`emu/src/sdl_console.c`)**: Added `SDL_GetError()` diagnostics on all `sdl_console_open()` / color-head creation failures and automatic fallback to `"software"` rendering (and `x11`/XWayland when Wayland EGL/Vulkan drivers fail due to host glibc/Mesa skew, unless `SDL_VIDEODRIVER` is explicitly pinned).

### 1.2G Complete Patched & All-Layered-Products Genera 8.3 Image Builder
- **`scripts/build-complete-genera-image.sh` + Extended `s7` Auto-Installer (`scripts/genera-autoinstall.scm`, `scripts/run-genera-autoinstall.sh`)**: End-to-end unattended pipeline building a standalone `1200 MiB` (`1.2G`) FEPFS image (`450,000` LMFS blocks, `160,000` paging blocks) with `XL1200-EMU` + `XL1200-PATCHES` and all four Genera 8.3 layered-product CD-ROMs (`995854`, `995863`, `995865`, `995884` — Color/FrameThrower, C/Fortran/Pascal, Concordia/DNA/Joshua/KEE, Statice, CLIM 2.1; 34 systems verified on standalone cold boot).

### FrameThrower Hardware BOM Verification, Weitek XL Datasheets & 56-Bit ASQ Disassembler
- **Photon `PCBA 170857` Silicon Verification (`docs/hardware-reference/07-vme-color-graphics.md`)**: Cross-checked high-resolution board photography confirming the FrameThrower ASQ processor is a **Weitek XL-8136** Program Sequencing Unit + **Weitek XL-8137** 32-bit Integer Processing Unit (+ optional **XL-3132** FPU) driving 1× `PHOTON ASQ` ASIC, 8× `L1A3686 PHOTON DP`, 2× `L1A3707 PHOTON VDP`, 4× `Bt462KG135` RAMDACs, and `Bt438KC` clock generator.
- **3 New Pinned Component Datasheets (`scripts/assets.tsv`, `site/data/datasheets_meta.toml`)**: Archived Bitsavers Weitek XL-8000 / XL-8136 / XL-8137 / XL-3132 manuals (bringing the archive to **20** verified component datasheets).
- **100% 56-Bit ASQ Microcode Disassembler (`tools/ivasm/src/arch/framethrower/xl8000.lisp`, `ivasm disasm-asq`)**: Decodes the full 56-bit FrameThrower ASQ word (32-bit Weitek XL-8136/XL-8137 Bank 0 + 24-bit Photon Bank 1) with verified `brc`/`endloop` condition polarity (`c=0` false, `c=1` true). Disassembles **153,198 / 153,198** words (`0` unknown) across all 344 records of `microload-74.ibin` (including 248 diagnostic tests) and **418 / 418** words of `i328-framethrower.sync.~1~` (`28/28` SBCL unit tests, `34/34` CLI tests, `304/304` C↔CL golden checks).

### Packaging, Nix Cross-Compilation & Firmware Outputs
- **Nix `nixos-26.11` & Windows Cross-Build (`flake.nix`, `0.9.0`)**: Updated `nixpkgs` to `nixos-26.11` and switched Windows cross-compilation to `pkgsCross.mingw-msvcrt-x86_64`, bumping all four flake packages (`default`, `windows`, `linux-bundle`, `site`) to `0.9.0` with all **21/21** unit test suites passing natively on Linux and under Wine.
- **Clean-Room Boot PROM v1.1 (`prom/`)**: Current build outputs verified at `custom-rom.dump` (`9,860 B`, `1,962` words, `#xF8007162..#xF800790C`), split `115988-custom.bin`/`115989-custom.bin` (`65,536 B` each), and `custom-diag.flod` (`509 B`, `76` words).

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
