---
title: "Release v0.9: Symbolics FrameThrower, Full Genera PV (IVPV + IVFB), 1.2G Layered-Products Builder & 56-Bit ASQ Disassembler"
date: 2026-12-06
summary: "Tagged version 0.9 (0.9.0): completed Genera paravirtualization (IVPV Waves 2–3 uncaptured multi-head mouse, bidirectional VMA-page RPC + external sidecar proxy, path-jailed HOST: DMA filesystem, clipboard/time, and decoupled multi-head IVFB linear color), shipped Symbolics FrameThrower Milestones 4a–4c with --color-primary 1bpp CCU console, added a 1.2G complete patched + all-layered-products Genera 8.3 image builder (34 systems verified), confirmed Photon PCBA 170857 Weitek XL-8136/XL-8137 silicon with 3 archived datasheets, and added a 100%-coverage 56-bit FrameThrower ASQ microcode disassembler (ivasm disasm-asq)."
---

**Version `0.9` (`v0.9`, package version `0.9.0`) is tagged and ready.** Building on [v0.2](/news/2026-12-05-alu-tcp-checksums-macos-and-patch-tape/), this release completes the VMEbus color graphics stack, full Genera 8.3 host paravirtualization, unattended full-layered-products disk image creation, and hardware-verified FrameThrower ASQ microcode disassembly — all while keeping `libivory_core` frozen on **Core ABI v5** (`sizeof(IvoryCpu) == 4096`, `sizeof(IvoryMem) == 32768`, `sizeof(MerlinBoard) == 278528`).

### Genera Paravirtualization (`IVPV` Waves 2–3 + Decoupled `IVFB`)

- **Complete `IVPV` Control Card (`emu/src/vme_ivpv.c`, `emu/src/pv_rpc_host.c`, `emu/include/ivory_pv_host.h`)**: Expanded the VME A32 `0x10000000` paravirtual card through Waves 2 and 3:
  - **Uncaptured Multi-Head Host Mouse**: Tracks cursor motion across monochrome and color SDL3 windows without grabbing the host pointer, delivering updates via VME ROAK IRQ4 (`VECTOR = 0x5E`, `IPL = 4`).
  - **Bidirectional VMA-Page RPC & External Sidecar Proxy (`--pv-rpc-socket`)**: Uses a 4 KiB VMA-page mailbox to run Lisp evaluation and `compile-load` operations from `debug_ctl` (`pv-status`, `pv-mouse`, `rpc-ping`, `rpc-eval`, `rpc-compile-load`) or external host clients connected over Unix sockets / Win32 Named Pipes.
  - **Zero-Copy `HOST:` DMA Filesystem (`--pv-host-dir`)**: Exposes a path-jailed host directory tree to Genera via `IVPV` DMA descriptors (`open`, `read`, `write`, `stat`, `readdir`, `unlink`, `rename`, `mkdir`).
  - **Host Clipboard & Atomic UTC Wall Clock**: Exchanges clipboard text with SDL3 and exposes monotonic/UTC host wall-clock registers, with full `VME0` snapshot serialization and `test_vme_ivpv` (`6/6`).
- **Decoupled `IVFB` Linear Color Card (`emu/src/vme_ivfb.c`)**: Dedicated multi-head VME A32 `0x14000000` framebuffer (`--vme-ivfb`, `--ivfb-heads 1..4`) supporting 8-bpp CLUT and 32-bpp truecolor modes, 32×32 ARGB32 hardware cursor, and independent SDL3 windows.
- **MIT `XL1200-EMU` Genera 8.3 System (`lisp/xl1200-emu/`)**: Expanded to 10 source files (9 `.lisp` modules + `xl1200-emu.system`) and 124 exports, adding a wired 29-bit-fixnum IRQ4 ISR, `:fg 32` screen-switch daemon, `PV-VME-TRANSPORT-AGENT`, `HOST:` `fs:file-access-path` host filesystem driver, `IVFB` screen driver, and Command Processor commands.

### Symbolics FrameThrower Color Graphics (Milestones 4a–4c & `--color-primary`)

- **Photon Rev 2 VMEbus Board (`emu/src/vme_framethrower.c`, `emu/include/ivory_framethrower.h`)**:
  - **512 MiB Mode Segments & Unfolded 1bpp CCU Primary Console (`--color framethrower --color-primary`)**: Supports both dual-head operation (system 8, `0x20000000..0x3FFFFFFF`) and single-head primary CCU operation (system 0, `0x00000000..0x1FFFFFFF`). In `--color-primary` mode, the `microui` workbench and passive XL1200 LED bezel attach to the FrameThrower window while Merlin I/O 0 SLB keyboard, mouse, and beeper stay active, booting unmodified IFEP and Genera 8.3 directly on the FrameThrower console.
  - **8 MiB VRAM, DP-ALU/Fill, 5-Opcode ASQ Handshake & BIT Scanout**: Implements the 10-word Buffer Info Table (8/16/32-bpp scanout), DP-ALU/fill paths, and 5-opcode ASQ sync handshake (`microload-74.ibin` / `i328-framethrower.sync`).
  - **`*MAIN-QUEUE*` Command-Queue HLE & Diagnostics**: Accelerates Genera Color / FrameThrower command-queue operations, adds a FrameThrower/Univision selector to `Machine Setup`, captures `color-screen.ppm` inside `Bug Dump` `.zip` archives, persists state in `VME0` snapshots, and passes `test_vme_framethrower` (`4/4`).
  - **SDL3 Wayland Fallback & Error Diagnostics (`emu/src/sdl_console.c`)**: Logs `SDL_GetError()` on display/renderer failures and automatically falls back from Wayland to X11/XWayland + software rendering when host EGL/Mesa libraries cannot load under older bundled/Nix glibc (unless `SDL_VIDEODRIVER` is explicitly pinned).

### 1.2G Complete Patched & All-Layered-Products Genera 8.3 Image Builder

- **`scripts/build-complete-genera-image.sh` + Extended `s7` Auto-Installer (`scripts/genera-autoinstall.scm`, `scripts/run-genera-autoinstall.sh`)**: Builds a standalone `1200 MiB` (`1.2G`) FEPFS disk image (`450,000` LMFS blocks, `160,000` paging blocks) unattended over DUSCC Ch.B serial expect, installing `XL1200-EMU`, `XL1200-PATCHES`, and all four Genera 8.3 layered-product CD-ROMs (`995854`, `995863`, `995865`, `995884` — Color/FrameThrower, C/Fortran/Pascal, Concordia/DNA/Joshua/KEE, Statice, and CLIM 2.1). Verified with 34 Genera 8.3 systems loaded cleanly on standalone cold boot.

### FrameThrower Silicon BOM, Weitek XL Datasheets & 56-Bit ASQ Disassembler

- **Photon `PCBA 170857` Hardware Verification ([Hardware Reference Vol. 7](/docs/hardware-reference/07-vme-color-graphics/))**: High-resolution board photography confirmed the FrameThrower ASQ microcode engine is a **Weitek XL-8136** Program Sequencing Unit paired with a **Weitek XL-8137** 32-bit Integer Processing Unit (plus optional **XL-3132** FPU socket), driving 1× `PHOTON ASQ` ASIC, 8× `L1A3686 PHOTON DP`, 2× `L1A3707 PHOTON VDP`, 4× `Bt462KG135` RAMDACs, and a `Bt438KC` clock generator.
- **Component Datasheet Archive Expanded to 20 PDFs ([Datasheets Archive](/docs/datasheets/))**: Added three Bitsavers Weitek XL-8000 / XL-8136 / XL-8137 / XL-3132 manuals to `scripts/assets.tsv` and `site/data/datasheets_meta.toml`.
- **100% 56-Bit ASQ Microcode Disassembler (`tools/ivasm/src/arch/framethrower/xl8000.lisp`, `ivasm disasm-asq`)**: Decodes all 56 bits of every FrameThrower ASQ microinstruction (32-bit Weitek XL-8136/XL-8137 Bank 0 + 24-bit Photon Bank 1), with `brc`/`endloop` branch-polarity (`c=0` false, `c=1` true) verified directly against Symbolics diagnostic tests (`Ucode-Cond-Bit-Test`, `Ext4-Interrupt-Test`, `Neut-Test`, `Overide-Neut-Test`). Disassembles **153,198 / 153,198** words (`0` unknown) across all 344 records of `microload-74.ibin` (including 248 diagnostic routines) and **418 / 418** words of `i328-framethrower.sync.~1~`.

### Verification

- **Linux Native (`SDL_AUDIODRIVER=dummy make -C emu clean all test test-e2e`)**: `21/21` unit test suites passed (including `test_vme_ivpv` and `test_vme_framethrower`), `6/6` puppet E2E checks passed, and live `fep330/rom.dump` `e2e_suite.scm` checks passed.
- **Windows MinGW-w64 + Wine (`TARGET_OS=windows all dist-win test-win`, Nix `nixos-26.11` `mingw-msvcrt-x86_64`)**: `21/21` Windows `.exe` unit test suites passed under Wine (`0` skipped).
- **`tools/ivasm/` & `prom/`**: `28/28` SBCL unit tests (including Weitek XL-8136/XL-8137 + Bank 1 ASQ decode and polarity checks), `34/34` CLI tests, `304/304` C↔CL golden checks, and clean `prom/` rebuild (`custom-rom.dump` `9,860 B` / `1,962` words, `custom-diag.flod` `509 B` / `76` words).
- **Datasheets, Site & Nix Packaging**: `20/20` datasheets verified (`./scripts/fetch-assets.sh --datasheets --check`), `hugo --noBuildLock --source site --minify` succeeded with zero warnings, `./scripts/check-human-prose.sh --against origin/master` passed, and `nix build --no-link .#site .#default .#windows .#linux-bundle` (`nixos-26.11`) built cleanly at version `0.9.0`.
- **ELF/ABI v5 Hygiene**: `0` writable `.data`/`.bss` bytes across `emu/build/obj/core/*.o`; `libivory_core.so` exports only `ivory_core_get_api` and links only `libc`/`libm`.
