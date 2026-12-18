# Ivory — Symbolics XL1200 Hardware Emulator

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/assets/ai-stamp-dark.svg">
  <img align="right" width="228" src="docs/assets/ai-stamp.svg" alt="Yes, it's coded by AI — Runaway Experiment — Started as a weekend test, got out of hand">
</picture>

**[Live Documentation & Hardware Reference](https://unya.github.io/xl1200-emu/)** · **[Engineering Roadmap](docs/ROADMAP.md)** · **[Project History](docs/HISTORY.md)**

A register-level emulator developed from scratch for the **Symbolics XL1200** Lisp Machine and its **Ivory Rev 4/4A** 40-bit tagged VLSI processor, written in C11 using available Symbolics program sources and manuals/PDFs as documentation. It boots unmodified Symbolics firmware starting from either the included clean-room open-source Boot PROM (`prom/`) or optional physical Front End Processor (FEP) Boot PROM dumps (`115988` + `115989` or combined `rom.dump`) through Genera 8.3.

The emulated platform covers the Merlin-II motherboard (with sparse expansion memory boards up to 776 MW and shared VMEbus / Cypress VIC068 bridge), Weitek W3x64 floating-point accelerator, WD33C93A SCSI-2 controller (disk, ISO-9660 and `.CUE`/`.BIN` CD-ROMs, SIMH tape, sparse overlays), Intel 82586 Ethernet (`libslirp` NAT and Linux TAP/L2 bridge verified with IPv4/TCP, Chaosnet `0x0804`, and DECnet Phase IV `0x6003`), Signetics SCN68562 DUSCC dual serial + Intel 8237A DMAC, Mostek MK48T02 NVRAM/TOD clock, 1152×880 monochrome console + authentic console beeper audio, VMEbus color graphics (**Univision UDC-3400** and **Symbolics FrameThrower** Photon + `--color-primary` CCU console), and optional Genera paravirtualization (**`IVPV`** idle/mouse/RPC/`HOST:` DMA + decoupled **`IVFB`** multi-head linear color).

![Symbolics Genera 8.3 running in ivory-xl1200](docs/assets/screenshots/genera-desktop.png)

> [!IMPORTANT]
> **No Symbolics binaries, ROMs, disk images, CD-ROM images, or manuals are included in this repository.**
> An original Boot PROM dump is **not** required: you can build the included clean-room open-source Boot PROM (`make -C prom`) and boot directly from a user-supplied Genera 8.3 distribution CD-ROM (not OpenGenera) or FEPFS disk. See [Building the Clean-Room Boot PROM](#building-the-clean-room-boot-prom) and [Files You Must Supply](#files-you-must-supply).

---

## Features

- **Hot-reloadable hardware core (`libivory_core.so` / `.dll`, ABI v6)**: Stateless core shared library with frozen page-aligned state structs (`sizeof(IvoryCpu) == 4096`, `sizeof(IvoryMem) == 32768`, `sizeof(MerlinBoard) == 278528`), zero writable `.data`/`.bss` across all `31` `CORE_OBJS`, shared Merlin-II VMEbus / VIC068 bridge (`vme_bus.c`), and live reload without rebooting Genera.
- **4-tier CPU acceleration (unified on x86-64-v3 + strict-W^X JIT) & sparse RAM expansion**: Portable GNU C direct-threaded loop (`portable`, ~45–57 MIPS on Genera 8.3), isolated x86-64-v3 AVX2 page decoder (`avx2_c`/`v3_c`, 2.8× faster page decode with inlined scalar PHT hashing/probing), OS-independent SysV AMD64 / Windows x64 `BMI1`/`BMI2` assembly fast loop (`avx2`/`v3`, ~93–125 MIPS), and a default strict-W^X basic-block x86-64 JIT compiler (`auto`/`jit`, `128 MiB` 2 MiB-aligned THP hugepage arena on Linux / `64 KiB` slabs on Windows, `2,048`-page `IvoryDcache`, split I/D map cache, 13 decode-time superinstructions, `jit_l0[2048]`, selective `0016`/`0017` oldspace invalidation — **111–122 MIPS** on full Genera 8.3 Boot+Load and Full GC, **5.8×–6.0×** faster than the pre-campaign baseline, 100% bit-exact lockstep). Select at runtime via `IVORY_ACCEL` (`auto`/`jit`, `avx2`/`v3`, `avx2_c`/`v3_c`, `portable`; legacy `avx512`/`avx512_c` aliases map to `avx2`/`avx2_c` after empirical AVX-512 retirement). Paired with sparse demand-zero RAM backing across Bank 0 (`8 MW`) plus Merlin-II Expansion Boards `#0`–`#2` (up to `776 MW`).
- **Color graphics, console audio & Genera paravirtualization**: Optional VMEbus **Univision UDC-3400** (3× Bt458 RAMDACs, full Intel 82786 GP/DP, dual-head SDL3) and **Symbolics FrameThrower** (Photon Rev 2 512 MiB segments with 170 MHz Bt461 RAMDAC IDs, configurable 4-board 32 MiB secondary / 1-board 8 MiB `--color-primary` CCU console via `--framethrower-boards`, BIT 8/16/32bpp fused-AVX2 zero-copy scanout, default **56-bit ASQ LLE** [`--framethrower-mode auto|lle|hle`, `--framethrower-strict`; legacy 41-opcode `*MAIN-QUEUE*` HLE opt-in via `hle`] running independent per-board Weitek `XL-8136`/`XL-8137` + `PHOTON ASQ` ASIC + 8× `L1A3686` DPs over native planar VRAM + P3 FIFOs + per-scanline `EXT1` sync, accelerated past real 12 MHz Photon silicon by AVX2 DP ops, opportunistic 4-board lockstep, and strict-W^X x86-64 ASQ & opt-in **TI `TMS34082` FPU** [`--framethrower-fpu`] JITs with runtime-gated inline `AVX-512VL`, optional **AVP video/framegrabber boards** [`NTSC/PAL-AVP`, `601-AVP`, `UNIVERSAL-AVP` with live Am2910A sync sequencers, `RGB-to-601`/`601-LUT`/`STATIC-K` DVC loopback, DP context-3 plane-masked & interlaced field capture, live SDL3 `camera[:idx]` & TCP streaming Y4M `--framethrower-video-in` / `--framethrower-video-out`], plus `VFT0` v3 / `AVP0` v2 snapshots, `IvoryCheckpoint` COW rewind, and `debug_ctl ft`), authentic XL1200 console beeper via SDL3 (with virtual-clock `.wav` sidecar for `.y4m` recordings), and full **`IVPV` + `IVFB`** paravirtualization (upper VME A32 `0xFE000000` / `0xF8000000` for FrameThrower CCU coexistence: idle yield, uncaptured multi-head mouse with IRQ4 vector `0x60`, bidirectional VMA-page RPC + `--pv-rpc-socket` external sidecar proxy, path-jailed `HOST:` DMA filesystem, clipboard/time, and 1–4 head linear color `IVFB`) paired with the MIT `XL1200-EMU` Genera 8.3 system (`lisp/xl1200-emu/`).
- **SDL3 + `microui` workbench**: Passive 28 px XL1200 front-panel LED bezel, 28 px auto-hiding top menu bar, embedded 15 px / 18 px antialiased Inter font, 6 floating windows (`Machine Setup`, `Disk & Image Tools`, `Network & Serial`, 4-tab symbolic `Debug & Snapshots`, `Video Recording`, `s7 Lisp REPL`), single-button symbolic `Bug Dump` (`.zip` diagnostic archiver incl. `color-screen.ppm`), automatic SDL3 Wayland→X11/software fallback with `SDL_GetError()` diagnostics, authentic `c-h-Function` / `c-m-h-Function` and `Send NMI (Drop to FEP)` breaks, and 9 switchable keyboard profiles.
- **Symbolic debugger, profiler & cross-platform IPC**: 40-bit Ivory disassembler (`disasm`) developed from scratch, read-only Genera symbol/stack/trap walker (`bt-sym`, `inspect`, `trap-info`), on-demand flamegraph profiler (`sample-sym`), and live `AF_UNIX` / Win32 Named Pipe / dual-stack TCP control ([`scripts/xl1200-ctl.sh`](scripts/xl1200-ctl.sh), [`scripts/xl1200-ctl.py`](scripts/xl1200-ctl.py)).
- **Clean-room Boot PROM (`prom/`) & portable CL assembler (`tools/ivasm/`)**: Open-source `"IFEP prom"` (`v330`) Boot PROM v1.1 (`1,985` words, `9,975 B`) with 1bpp framebuffer console, 3-second interruptible countdown, interactive SCSI `0..6` boot menu (FEPFS disks + ISO-9660 CD-ROMs, plus `labl-color-startup-dpn` propagation for FrameThrower CCU boot), custom `.flod` overlays (`509 B`, `76` words), and a clean-room diagnostic PROM (`prom/diag/` → `emu/tests/fixtures/diag-prom.dump`) driving the 4-pair parallel differential lockstep suite (`test_diff_lockstep`: `step-oracle vs portable64-c`, `portable64-c vs avx2-c`, `portable64-c vs avx2-asm +hot-reload`, and `portable64-c vs jit-x64 +hot-reload`), all assembled with the standalone SBCL/ECL/CLISP & native **Symbolics Genera 8.3** `ivasm` toolchain (including `.IBIN` FASL codec/`unbin` CLI, full 56-bit FrameThrower Weitek `XL-8136`/`XL-8137` + Bank 1 ASQ, TI `TMS34082` FPU, and AMD `Am2910A` AVP microcode assemblers/disassemblers `ivasm asm-asq`/`disasm-asq`, plus `CP:DEFINE-COMMAND` live Photon loaders on Genera).
- **`s7` Scheme configuration, auto-installer & L2 networking**: Declarative `(define-machine ...)` files, custom menu/hotkey `(define-action ...)` entries, cooperative `call/cc` wait tasks, in-process DUSCC Ch.B `script` serial expect, unattended Genera 8.3 auto-installers ([`scripts/run-genera-autoinstall.sh`](scripts/run-genera-autoinstall.sh) and 1.2G complete patched + all-layered-products builder [`scripts/build-complete-genera-image.sh`](scripts/build-complete-genera-image.sh)), and an isolated Linux L2 bridge helper ([`scripts/xl1200-net-bridge.sh`](scripts/xl1200-net-bridge.sh)) verified with two live Genera 8.3 nodes speaking IPv4/TCP, Chaosnet (`0x0804`), and DECnet Phase IV (`0x6003`).
- **Storage, snapshots, disk & documentation tooling**: Sparse `.snap` v2 saves, copy-on-write time-travel checkpoints, non-destructive `.ovl` SCSI disk overlays, direct MiSTer FPGA 1,536-byte padded `.vhd` and `.CUE`/`.BIN` CD-ROM mounting, embedded/CLI `ivory-fep-convert` (FEPFS creation, offline `--extract`/`--inject` with `--text` LispM conversion, Genera Distribution `.TAPE` builder `--create-dist-tape`, SIMH `--wrap-simh-tap`, MiSTer `.vhd` ↔ `.raw`, and pure-C11 MacIvory raw/APM/Classic HFS hidden-volume conversion), [`scripts/build-xl1200-patch-tape.sh`](scripts/build-xl1200-patch-tape.sh), plus companion Common Lisp documentation tools [`tools/doc-convert/`](tools/doc-convert/README.md) (`ivory-doc-convert` for Symbolics `.sab` → Markdown/Org/searchable PDF) and [`tools/doc-examiner/`](tools/doc-examiner/README.md) (`ivory-doc-examiner`, a McCLIM 6-pane Symbolics Document Examiner viewer with `clim-styles`, binary-graphics rendering, continuous scrolling, and Genera-style who-line/pointer-doc bars).
- **Cross-platform (`v0.12.3`) & unpack-and-run release bundles**: Native Linux x86_64, Windows x86_64 (MinGW-w64 `nixos-26.11` / `mingw-msvcrt-x86_64` + Wine and native MSYS2 CI), and macOS Apple Silicon (`arm64`) + Intel (`x86_64`) via GitHub Actions CI (`macos-ci.yml`) and tag-triggered multi-platform release builds (`release.yml`). All **24** unit test suites (including `test_framethrower_asq`, `test_video_in`, and `test_diff_lockstep`) run natively on Linux, macOS, and Windows/Wine, and release archives ship self-contained with the clean-room Boot PROM (`prom/`), ready-to-run `xl1200.scm` (with `genera-autoinstall.scm` wired into the GUI **Actions** menu), scripts, `lisp/xl1200-emu/`, and the live debug skill.

---

## Screenshots

### Dual-Monitor XL1200 + 4-Board FrameThrower (Photon Rev 2 LLE & AVP Live Capture)

| 3D Gouraud Render (4-Board LLE + TMS34082 FPU) | 24-Bit Color, RGB Cube & Calibration Wedges |
| :---: | :---: |
| ![Dual-monitor 3D Gouraud render on FrameThrower LLE](docs/assets/screenshots/framethrower-3d-gouraud.png) | ![Dual-monitor 24-bit color showcase on FrameThrower LLE](docs/assets/screenshots/framethrower-genera-color.png) |

| Live TCP Video Capture (AVP → DVC → DP ctx 3) | 7-Board Probe & AVP Hardware Diagnostics |
| :---: | :---: |
| ![Dual-monitor live AVP/DVC video capture](docs/assets/screenshots/framethrower-avp-framegrab.png) | ![Dual-monitor 7-board probe and AVP diagnostics](docs/assets/screenshots/framethrower-diagnostics.png) |

> **Live Capture Clip**: Watch the synchronized dual-monitor real-time TCP Y4M → FrameThrower AVP/DVC video capture recording ([`framethrower-avp-live-capture.mp4`](docs/assets/screenshots/framethrower-avp-live-capture.mp4), 6.2 s, H.264 — also embedded directly on the [project website](https://unya.github.io/xl1200-emu/#screenshots)).

### Workbench & Genera 8.3 Console

| XL1200 Workbench (`Machine Setup`) | Video Recording UI (`.y4m`) |
| :---: | :---: |
| ![Machine Setup workbench](docs/assets/screenshots/workbench-setup.png) | ![Video Recording workbench](docs/assets/screenshots/workbench-video-rec.png) |

| XL1200 FEP 3.30 Cold Boot (`FEP>`) | Genera 8.3 Zmacs Editor |
| :---: | :---: |
| ![FEP 3.30 prompt](docs/assets/screenshots/fep-prompt.png) | ![Genera 8.3 Zmacs](docs/assets/screenshots/genera-zmacs.png) |

| Genera 8.3 Document Examiner | Genera 8.3 Peek (Processes) |
| :---: | :---: |
| ![Genera 8.3 Document Examiner](docs/assets/screenshots/genera-doc-examiner.png) | ![Genera 8.3 Peek](docs/assets/screenshots/genera-peek.png) |

---

## Easy Build & Packaging

The top-level [`Makefile`](Makefile) exposes all local builds, cross-platform distribution bundles, test suites, and the Hugo live-reload dev server (automatically wrapping commands in `nix develop` when Nix is installed and you are outside a dev shell; override with `USE_NIX=0`):

```bash
make                     # list all targets and tunable variables (HUGO_PORT, JOBS, USE_NIX, ...)
make all                 # build local emulator (emu/), clean-room Boot PROM (prom/), and Hugo site (_site/)
make emu                 # build C11 emulator (ivory-xl1200, libivory_core.so, ivory-fep-convert)
make prom                # assemble clean-room Boot PROM (custom-rom.dump + 115988/115989) & custom-diag.flod
make site-serve          # start Hugo live-reload dev server at http://127.0.0.1:1313/ (aliases: make serve, make dev)
make test                # run emulator unit tests, ivasm SBCL suite, and human-prose lint
make windows             # Win64 cross-build + .zip archive (dist/ivory-xl1200-windows-x86_64.zip)
make linux-bundle        # self-contained Linux .tar.gz + .run (bundled ld-linux, no FUSE)
make dist-all            # build all distribution artifacts (linux, windows, linux-bundle, site, prom)
make clean               # remove emu/, prom/, _site/, and dist/ build outputs
```

You can also invoke [`scripts/build.sh`](scripts/build.sh) directly for an interactive menu or `--test` staging flags:

```bash
./scripts/build.sh                   # interactive target menu
./scripts/build.sh linux --test      # local Linux binaries -> dist/linux-x86_64/ (+ 24 unit tests)
./scripts/build.sh windows --test    # Win64 cross-build + Wine tests -> dist/ivory-xl1200-windows-x86_64.zip
./scripts/build.sh linux-bundle      # self-contained Linux .tar.gz + .run (bundled ld-linux, no FUSE)
./scripts/build.sh site --serve      # generate static docs website into _site/ and preview locally
./scripts/build.sh all --test        # build all targets
```

Direct Nix and sub-directory `make` commands also work:

```bash
nix build                 # result/bin/{ivory-xl1200,libivory_core.so,ivory-fep-convert}
nix build .#boot-prom     # clean-room Boot PROM v1.1 (custom-rom.dump + split EPROMs + custom-diag.flod)
nix build .#windows       # Windows x86_64 unpack-and-run distribution bundle
nix build .#linux-bundle  # self-contained Linux x86_64 .tar.gz and .run
nix build .#site          # static website + documentation
nix develop               # dev shell with SDL3, libslirp, glib, zip, patchelf, makeself, hugo, sbcl
make -C emu -j all test   # build into emu/build/ and run 24 unit tests (exit 77 = SKIP without ROM)
make -C prom              # assemble clean-room Boot PROM (custom-rom.dump + 115988/115989), custom-diag.flod & diag-prom.dump
make -C tools/ivasm test-all  # run SBCL/ECL/CLISP, C<->CL golden & round-trip assembler suites
```

Without Nix, install a C11 compiler (`gcc` or `clang`), GNU `make`, `pkg-config`, `SDL3`, `libslirp`, and `glib-2.0` (plus `sbcl`, `ecl`, or `clisp` for `prom/`, and `hugo` for `site/`), then run the same top-level `make` targets directly.

### Building the Clean-Room Boot PROM

This repository includes an open-source clean-room XL1200 Boot PROM (`prom/`) assembled with the portable Common Lisp toolchain in [`tools/ivasm/`](docs/ivory-assembler.md) (no proprietary Boot PROM dump required). It requires **SBCL** (default), **ECL**, or **CLISP** (all included in `nix develop`):

```bash
# Assemble the clean-room Boot PROM (plus split 64 KiB EPROM images and sample .flod overlay)
nix develop --command make -C prom        # or plain `make -C prom` if sbcl is on PATH

# Alternate Common Lisp runtime (ecl or clisp):
IVASM_LISP=ecl make -C prom clean all

# Inspect assembled sections, entry VMA, and overlay metadata:
make -C prom inspect
```

Build outputs in `prom/build/`:
- `custom-rom.dump` (`9,975 B`, `1,985` words) — combined `"IFEP prom"` (`u32@9 = 330`, `'J'`) image with 1bpp framebuffer console, 3-second interruptible countdown, interactive SCSI `0..6` boot menu (FEPFS hard disks + ISO-9660 CD-ROMs), and `labl-color-startup-dpn` propagation (`VMA-BOOT-COLOR-STARTUP-DPN` `0xF8000F37`) for FrameThrower CCU boot.
- `115988-custom.bin` + `115989-custom.bin` (`64 KiB` each) — split EPROM images matching physical 27C512 layout.
- `custom-diag.flod` (`509 B`, `76` words) — sample IFEP 328 dynamic overlay (`Show Emulator Info`).
- `../emu/tests/fixtures/diag-prom.dump` (`5,410 B`) — clean-room diagnostic PROM (`prom/diag/`) used by `test_diff_lockstep` (verified byte-identical via `make -C prom check-diag`).

See [`docs/custom-boot-prom.md`](docs/custom-boot-prom.md) for the full architecture, LED codes, memory map, and `.flod` overlay guide.

---

## Quickstart

> **Prebuilt Release Bundles**: Tagged GitHub Releases publish self-contained unpack-and-run archives for **Linux (`amd64` `.tar.gz`/`.run`)**, **Windows (`x86_64` `.zip`)**, and **macOS (`arm64` & `x86_64` `.tar.gz`)** with the clean-room Boot PROM (`prom/custom-rom.dump`), ready-to-run `xl1200.scm` (including `genera-autoinstall.scm` in the GUI **Actions** menu), scripts, `lisp/xl1200-emu/`, and `skills/xl1200-live-debug/SKILL.md`. Unpack the archive and launch `./ivory-xl1200` (or `ivory-xl1200.exe`) directly.

1. Or build the emulator and clean-room Boot PROM from source:
   ```bash
   make emu prom          # or `make all` to also build the static site into _site/
   ```
2. Launch the GUI:
   ```bash
   ./emu/build/ivory-xl1200                      # or: --config xl1200.scm
   ```
   Interactive GUI runs start **powered off** (`POWER OFF` on the front-panel LED strip).
3. Open **Machine → Configure Machine...**:
   - Under **Firmware & Memory**, select `prom/build/custom-rom.dump` (leave **Boot PROM high** empty). *If you prefer to use original Symbolics Boot PROM dumps instead, select your low chip `115988-<rev>.bin` (its `115989-<rev>.bin` sibling is filled in automatically) or a combined 128 KiB `rom.dump`.*
   - Under **Disks & SCSI**, attach your FEPFS disk image (Target 0 / `FEP7:`) and/or Genera 8.3 distribution CD-ROM (Target 4 / `CART11:`).
4. Click **Save & Power On** (or **Power On** in the top menu bar). Press any key during the 3-second countdown to open the interactive SCSI `0..6` boot device menu, or let it auto-boot.

From the command line:

```bash
# Boot directly with the clean-room Boot PROM (FEPFS disk and/or Genera 8.3 CD-ROM)
./emu/build/ivory-xl1200 --rom prom/build/custom-rom.dump \
  --disk-overlay disks/genera83.raw --cdrom genera-8-3.iso --autostart

# Optional: using original Symbolics Boot PROM dumps (split 115988/115989 or combined rom.dump)
# A lone --rom 115988-*.bin auto-pairs its 115989 sibling.
./emu/build/ivory-xl1200 --rom 115988-e.bin --rom-hi 115989-e.bin --autostart
./emu/build/ivory-xl1200 --rom rom.dump --autostart

# Headless execution (--headless, --puppet, and --script always power on immediately)
./emu/build/ivory-xl1200 --headless --rom prom/build/custom-rom.dump --steps 1000000
```

Copy [`emu/xl1200.scm.example`](emu/xl1200.scm.example) to `xl1200.scm` to persist your machine identity, ROMs, SCSI targets, networking, serial ports, and custom `s7` actions:

```scheme
(define-machine
  :rom       "prom/build/custom-rom.dump"       ; or original split '("115988-e.bin" "115989-e.bin")
  :autostart #f                                 ; GUI starts powered off by default
  ...)
```

---

## Files You Must Supply

None of the following Symbolics assets are distributed with or linked from this repository. With the included clean-room Boot PROM (`prom/`), you only need a user-supplied Genera 8.3 CD-ROM (not OpenGenera) or an existing XL1200/MacIvory disk image:

| Asset | Expected file name(s) | Format |
| :--- | :--- | :--- |
| **Distribution CD-ROM** *(for fresh install)* | `*.iso` | Genera 8.3 ISO 9660 distribution image (2,048-byte sectors, not OpenGenera) |
| **FEP / LMFS disk images** *(optional)* | `*.raw`, `*.vhd`, `*.img` | Raw XL1200 SCSI disk (1,280-byte sectors), MiSTer FPGA 1,536-byte padded `.vhd` (mounted directly or convertible via `ivory-fep-convert`), or MacIvory raw/APM/HFS image convertible via `ivory-fep-convert` |
| **Genera world** *(optional)* | `*.ilod`, `*.vlod` | Ivory world load file |
| **IFEP kernel / overlay** *(optional)* | `*.fep`, `*.flod` | Disk/CD-resident IFEP kernel & dynamic overlays (included on Genera 8.3 media) |
| **Original Boot PROM** *(optional — `prom/` included)* | `115988-<rev>.bin` + `115989-<rev>.bin`, *or* `rom.dump` | Two 64 KiB EPROM dumps or combined 128 KiB `IFEP prom` image (only needed if you specifically want the stock Symbolics Device PROM) |

### Optional public reference material

Developer docs in `docs/` cite public scans of Symbolics manuals and the MacIvory Support 4.2 disk image. Fetch them into git-ignored local paths with pinned SHA-256 verification ([`scripts/assets.tsv`](scripts/assets.tsv)):

```bash
scripts/fetch-assets.sh --docs        # bitsavers Symbolics PDFs -> I_Machine/, bitsavers/
scripts/fetch-assets.sh --datasheets  # 20 verified XL1200 / Merlin-II / VME / Weitek chip datasheets -> datasheets/
scripts/fetch-assets.sh --check       # verify sha256 of local copies (offline)
```

---

## Documentation, History & Roadmap

All documentation below is also published on the **[GitHub Pages documentation site](https://unya.github.io/xl1200-emu/)** (or preview locally via `make site-serve`):

- **[Project History](docs/HISTORY.md)** — From 2018 manual research through the Rust prototype, the from-scratch C11 reboot, and notes from the agent swarm.
- **[Engineering Roadmap](docs/ROADMAP.md)** — Completed milestones (x86-64-v3 + strict-W^X JIT acceleration, GUI/`s7`/Windows, symbolic debugger/profiler, `ivasm` assembler, clean-room Boot PROM, sparse RAM expansion, VMEbus/VIC068, console audio, Genera PV `IVPV`/`IVFB`, Univision & FrameThrower color graphics + full 56-bit ASQ LLE & TI `TMS34082` FPU, 1.2G layered-products auto-installer) and remaining next-phase plans (Chaosnet/PCAP/Npcap networking, baseline x86-64/ARM64 portability, optional multithreaded host I/O).
- **[Genera Chaosnet Protocols & Site Bootstrap](docs/chaosnet-protocols-and-site-bootstrap.md)** — Reverse-engineered Genera 8.3 Chaosnet L2 (`0x0804`), Chaos ARP (`0x0806`), 16-byte NCP headers/opcodes, RUT cost rules, and site-bootstrap wire protocols (`WHO-AM-I`, `TIME`, `NAMESPACE`, `STATUS`, `QFILE`/`NFILE`).
- **[Gabriel Lisp Benchmarks](docs/gabriel-benchmarks.md)** — Side-by-side Gabriel suite timings extracted from MiSTer FPGA ([`GABRIEL.TEXT`](docs/benchmarks/GABRIEL.TEXT)) and `ivory-xl1200` `v0.10` JIT ([`GABRIEL-EMU.TEXT`](docs/benchmarks/GABRIEL-EMU.TEXT)) vs. real Symbolics 3600+IFU, XL1200/MacIvory III, and VLM systems.
- **[Clean-Room XL1200 Boot PROM & Overlays](docs/custom-boot-prom.md)** — Building and running `prom/` (`custom-rom.dump`, split `115988`/`115989`, 3s interruptible SCSI `0..6` boot menu, 1bpp framebuffer console, and `custom-diag.flod`).
- **[Ivory Assembler & Disassembler (`tools/ivasm/`)](docs/ivory-assembler.md)** — Portable ANSI CL CLI (`SBCL`/`ECL`/`CLISP`), canonical S-expression syntax, macro kit, `IFEP prom`/`.fep`/`.flod`/`.ibin` formats (`unbin` CLI), and 56-bit FrameThrower Weitek `XL-8136`/`XL-8137` + Bank 1 ASQ microcode disassembler (`disasm-asq`).
- **[IFEP Internals & Dynamic Overlays](docs/fep-internals-and-overlays.md)** — IFEP 328 memory map, Kernel UID matching, resident service ABI, and writing custom `.flod` commands.
- **[Troubleshooting & Live Debug Guide](docs/TROUBLESHOOTING.md)** — One-click `Bug Dump`, cross-platform `xl1200-ctl.py` (Unix sockets, Windows Named Pipes, TCP), `sample-sym` flamegraphs, and beta-tester playbook.
- **[C11 Emulator Architecture](docs/emulator/README.md)** — Core & acceleration, peripherals/backends, SDL3/`microui` GUI, `s7` scripting, snapshots, and debug IPC.
- **[Ivory & Merlin-II Hardware Reference](docs/hardware-reference/README.md)** — 7-volume hardware manual (`01`–`07`, including VME Color Graphics & FrameThrower) + canonical `ivory_hw.h`.
- **[Developer Guide](docs/DEVELOPER_GUIDE.md)** — Hardware invariants, codebase map, and build/test workflows.
- **[Keyboard Reference](docs/KEYBOARD_REFERENCE.md)** — Symbolics 88-key SLB mapping, 9 switchable host profiles, and mouse capture controls.
- **[Genera 8.3 CD-ROM Install Guide](docs/genera-8.3-cdrom-install.md)** — Installing Genera 8.3 onto a fresh FEPFS disk (manual, via `s7` Scheme auto-installer [`scripts/run-genera-autoinstall.sh`](scripts/run-genera-autoinstall.sh), 1.2G complete patched + all-layered-products builder [`scripts/build-complete-genera-image.sh`](scripts/build-complete-genera-image.sh), and patch tape builder [`scripts/build-xl1200-patch-tape.sh`](scripts/build-xl1200-patch-tape.sh)).

---

## Repository Layout

```text
.
├── emu/                     # C11 XL1200 emulator (developed from scratch)
│   ├── src/                 # CPU core (libivory_core), Merlin-II board, devices, SDL3/microui GUI, symbolic debugger, s7 shell
│   ├── include/             # Public headers, hardware register spec, hot-reload ABI v6
│   ├── tests/               # 23 unit test suites (incl. test_framethrower_asq & 4-pair test_diff_lockstep; exit 77 = SKIP without ROM) + puppet & s7 E2E suites
│   ├── vendor/              # microui (MIT), s7 Scheme (0BSD)
│   ├── Makefile             # Native Linux/macOS + MinGW-w64 Windows cross-build & Wine CI targets
│   └── xl1200.scm.example   # Sample machine configuration
├── lisp/xl1200-emu/         # MIT-licensed Genera 8.3 XL1200-EMU system (10 files, 124 exports: IVPV & IVFB)
├── prom/                    # Clean-room XL1200 Boot PROM v1.1 (src/), IFEP 328 overlay SDK (overlays/), and diagnostic PROM (diag/)
├── tools/ivasm/             # Portable ANSI Common Lisp multi-arch assembler/disassembler (Ivory + FrameThrower ASQ)
├── docs/
│   ├── assets/screenshots/  # Emulator screenshots (shared by README and static site)
│   ├── emulator/            # C11 emulator architecture, acceleration, backends, GUI & scripting
│   ├── hardware-reference/  # 7-volume hardware specs (Volumes 1–7 + ivory_hw.h)
│   └── *.md                 # HISTORY, ROADMAP, custom-boot-prom, ivory-assembler, TROUBLESHOOTING, topic plans
├── site/                    # Hugo static site (hugo.toml, content/, data/, layouts/, static/)
├── scripts/                 # build.sh, stage-release-extras.sh, bundle-macos-dylibs.sh, xl1200-ctl.{sh,py}, run-genera-autoinstall.sh, build-complete-genera-image.sh, xl1200-net-bridge.sh, build-xl1200-patch-tape.sh, test-framethrower-color-demos.py, fetch-assets.sh
├── .github/workflows/       # GitHub Pages (pages.yml), macOS arm64/x86_64 CI (macos-ci.yml), multi-platform tag Release CI (release.yml)
├── Makefile                 # Top-level build, test, packaging, and Hugo dev-server targets (`make help`)
├── flake.nix                # Nix packages (.#default, .#boot-prom, .#windows, .#linux-bundle, .#site) + dev shells
├── LICENSE                  # MIT
└── THIRD_PARTY_NOTICES.md
```

---

## License

This project's code, build scripts, website, and documentation are released under the [MIT License](LICENSE). Vendored libraries and embedded fonts retain their own licenses; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Symbolics, Genera, Ivory, MacIvory, and XL1200 are trademarks of their respective owners.
