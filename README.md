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

- **Dual-tier CPU execution & live hot-reload**: Runs Ivory Rev 4/4A code via a strict-W^X x86-64 JIT (~111–122 MIPS on Genera 8.3), ARMv8.0-A assembly (`cpu_arm64_loop.S`), or a portable C11 loop. The stateless `libivory_core` shared library (ABI v8, zero writable `.data`/`.bss`) hot-reloads without rebooting Genera. Details: [`docs/emulator/core-and-acceleration.md`](docs/emulator/core-and-acceleration.md).
- **Merlin-II platform & storage**: Emulates Bank 0 plus sparse expansion RAM up to 776 MW, Cypress VIC068 VMEbus, Weitek W3x64 FPA, WD33C93A SCSI-2 (disks, ISO-9660 / `.CUE`/`.BIN` CD-ROM, SIMH tape, `.ovl` overlays), DP8466 ESDI, 1–3 multi-IO boards (including IO1/IO2 serial & Ethernet), SCN68562 DUSCC async/sync serial (COP/BOP/Loop, SLB Console Ch. 2, physical `dev:` ports & POSIX `pty:`), SLB keyboard/brightness, MK48T02 NVRAM/TOD, 1152×880 monochrome console, and console beeper audio. Details: [`docs/emulator/peripherals-and-backends.md`](docs/emulator/peripherals-and-backends.md).
- **Networking & Genera server framework**: Intel 82586 Ethernet across IO0–IO2 (`--eth1`/`--eth2`) with `libslirp` NAT, Linux/Windows TAP, PCAP, `eth_mux`, and Chaosnet UDP (`CHUDP`), verified across IPv4/TCP, Chaosnet (`0x0804`), and DECnet Phase IV (`0x6003`), plus the portable Common Lisp Genera Network Server framework ([`tools/gns/`](tools/gns/)).
- **Multi-head VME color & paravirtualization**: Simultaneous SDL3 windows (or docked display tabs via `View -> Dock ... as Tab` / `Pop Out`) for **Univision UDC-3400**, **Symbolics FrameThrower** (Photon Rev 2 56-bit ASQ LLE, optional TI `TMS34082` FPU, ASQ/FPU JITs, 3 AVP video/framegrabber boards with live camera & TCP Y4M I/O), and **`IVPV`/`IVFB`** paravirtualization (idle yield, multi-head mouse, bidirectional RPC, `HOST:` DMA filesystem) paired with [`lisp/xl1200-emu/`](lisp/xl1200-emu/).
- **SDL3 + `microui` 4-window workbench**: 2× HiDPI antialiased Inter font & icon atlases, front-panel LED bezel, auto-hiding top menu bar, optional tabbed display docking for extra windows, 4 floating windows (`Machine Setup` with 4-bus ESDI/multi-IO tabs, `Net & Serial` tab, built-in **Create Disk / Tape Image** with XL1200 drive presets, and `Clone / Save As...`, `Serial Console` with `DEV`/`PTY` badges and live line params, `Keyboard Reference`, and upgraded `s7 Listener` with Tab completion, history & paren balance), directory-based `Bug Dump`, `$CONFIG_DIR/action-scripts/*.scm` drop-in actions, and 9 keyboard profiles.
- **Debugger, profiler, IPC & MCP server**: From-scratch 40-bit disassembler (`disasm`), Genera symbol/stack/trap walker (`bt-sym`, `inspect`, `trap-info`), flamegraph profiler (`sample-sym`), cross-platform `AF_UNIX` / Named Pipe / TCP control + `s7` eval ([`scripts/xl1200-ctl.py`](scripts/xl1200-ctl.py)), and a zero-dependency multi-instance MCP server with built-in PNG screenshot capture ([`docs/MCP_SERVER.md`](docs/MCP_SERVER.md), `nix run .#mcp`).
- **Clean-room Boot PROM v1.2 & `ivasm` toolchain**: Open-source `"IFEP prom"` (`prom/`, full 88-key SLB decode, SCSI `0..6` boot menu, FrameThrower CCU support) and diagnostic PROM (`prom/diag/`) driving the parallel COW-rewind lockstep harness (`test_diff_lockstep`), assembled by the portable ANSI CL + native Genera 8.3 assembler/disassembler [`tools/ivasm/`](tools/ivasm/) (covering Ivory Rev 4, OpenGenera VLM / Alpha AXP / `.vbin` / `.vlod`, and FrameThrower microcode).
- **Scripting, auto-install & disk tooling**: Embedded `s7` Scheme configs, cooperative `call/cc` tasks, unattended Genera 8.3 builders ([`scripts/README.md`](scripts/README.md)), fast snapshot-preload Lisp test harness (`scripts/xl1200-test-eval.sh`), sparse `.snap` v2 saves (including `VME0`/`ESDI`/`XIO0`/`SEXT` peripheral state), COW rewind checkpoints, and `ivory-fep-convert` (FEPFS, distribution `.TAPE`, SIMH `.tap`, MiSTer `.vhd`, MacIvory HFS). Companion CL doc tools live in [`tools/doc-convert/`](tools/doc-convert/README.md) and [`tools/doc-examiner/`](tools/doc-examiner/README.md).
- **Cross-platform builds & tests (`v0.13`)**: Native Linux x86-64/ARM64, Windows x86-64 (MinGW-w64 + Wine & MSYS2 CI), and macOS (`arm64`/`x86_64` CI), with **27** unit test suites and self-contained release archives shipping `prom/`, `xl1200.scm`, scripts, `lisp/xl1200-emu/`, and the live debug skill.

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

| XL1200 Workbench (`Machine Setup`) | XL1200 FEP 3.30 Cold Boot (`FEP>`) |
| :---: | :---: |
| ![Machine Setup workbench](docs/assets/screenshots/workbench-setup.png) | ![FEP 3.30 prompt](docs/assets/screenshots/fep-prompt.png) |

| Genera 8.3 Zmacs Editor | Genera 8.3 Document Examiner |
| :---: | :---: |
| ![Genera 8.3 Zmacs](docs/assets/screenshots/genera-zmacs.png) | ![Genera 8.3 Document Examiner](docs/assets/screenshots/genera-doc-examiner.png) |

| Genera 8.3 Peek (Processes) | Genera 8.3 Desktop |
| :---: | :---: |
| ![Genera 8.3 Peek](docs/assets/screenshots/genera-peek.png) | ![Genera 8.3 Desktop](docs/assets/screenshots/genera-desktop.png) |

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

Direct Nix and sub-directory `make` commands also work:

```bash
nix build                 # result/bin/{ivory-xl1200,libivory_core.so,ivory-fep-convert}
nix run .#mcp             # zero-dependency multi-instance MCP server (ivory-xl1200-mcp)
nix build .#boot-prom     # clean-room Boot PROM v1.2 (custom-rom.dump + split EPROMs + custom-diag.flod)
nix build .#windows       # Windows x86_64 unpack-and-run distribution bundle
nix build .#linux-bundle  # self-contained Linux x86_64 .tar.gz and .run
nix build .#site          # static website + documentation
nix develop               # dev shell with SDL3, libslirp, glib, zip, patchelf, makeself, hugo, sbcl
make -C emu -j all test   # build into emu/build/ and run 27 unit tests (exit 77 = SKIP without ROM)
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
- `custom-rom.dump` (`19,075 B`, `3,805` words) — combined `"IFEP prom"` (`u32@9 = 330`, `'J'`) Boot PROM v1.2 image with 1bpp framebuffer console, full 88-key SLB keyboard decode, 3-second interruptible countdown, ESDI + SCSI `0..6` boot menu (FEPFS hard disks + ISO-9660 CD-ROMs), interactive FEPFS formatter, and `labl-color-startup-dpn` propagation (`VMA-BOOT-COLOR-STARTUP-DPN` `0xF8000F37`) for FrameThrower CCU boot.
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
3. Open **Machine → Machine Setup...**:
   - Under **Firmware & Memory**, select `prom/build/custom-rom.dump` (leave **Boot PROM high** empty). *If you prefer to use original Symbolics Boot PROM dumps instead, select your low chip `115988-<rev>.bin` (its `115989-<rev>.bin` sibling is filled in automatically) or a combined 128 KiB `rom.dump`.*
   - Under **Disks & Storage**, attach your FEPFS disk image (Target 0 / `FEP7:`) and/or Genera 8.3 distribution CD-ROM (Target 4 / `CART11:`).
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

# Headless execution (--headless, --cmd, and --script always power on immediately)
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
- **[Engineering Roadmap](docs/ROADMAP.md)** — Completed milestones (x86-64-v3 + strict-W^X JIT & ARMv8.0-A/NEON acceleration, GUI/`s7`/Windows, symbolic debugger/profiler, `ivasm` assembler, clean-room Boot PROM v1.2, sparse RAM expansion, VMEbus/VIC068, console audio, Genera PV `IVPV`/`IVFB`, simultaneous Univision & FrameThrower color graphics + 56-bit ASQ LLE/FPU/AVP, Chaosnet `CHUDP`/PCAP/TAP networking + `tools/gns/`, 1.2G layered-products auto-installer) and remaining optional plans.
- **[Genera Chaosnet Protocols & Site Bootstrap](docs/chaosnet-protocols-and-site-bootstrap.md)** — Reverse-engineered Genera 8.3 Chaosnet L2 (`0x0804`), Chaos ARP (`0x0806`), 16-byte NCP headers/opcodes, RUT cost rules, and site-bootstrap wire protocols (`WHO-AM-I`, `TIME`, `NAMESPACE`, `STATUS`, `QFILE`/`NFILE`).
- **[Gabriel Lisp Benchmarks](docs/gabriel-benchmarks.md)** — Side-by-side Gabriel suite timings extracted from MiSTer FPGA ([`GABRIEL.TEXT`](docs/benchmarks/GABRIEL.TEXT)) and `ivory-xl1200` `v0.10` JIT ([`GABRIEL-EMU.TEXT`](docs/benchmarks/GABRIEL-EMU.TEXT)) vs. real Symbolics 3600+IFU, XL1200/MacIvory III, and VLM systems.
- **[Clean-Room XL1200 Boot PROM & Overlays](docs/custom-boot-prom.md)** — Building and running `prom/` (`custom-rom.dump`, split `115988`/`115989`, 3s interruptible SCSI `0..6` boot menu, 1bpp framebuffer console, and `custom-diag.flod`).
- **[Ivory Assembler & Disassembler (`tools/ivasm/`)](docs/ivory-assembler.md)** — Portable ANSI CL CLI (`SBCL`/`ECL`/`CLISP`), canonical S-expression syntax, macro kit, `IFEP prom`/`.fep`/`.flod`/`.ibin` + OpenGenera VLM / Alpha AXP / `.vbin` / `.vlod` formats (`unbin` / `disasm --vma`), and 56-bit FrameThrower Weitek `XL-8136`/`XL-8137` + Bank 1 ASQ microcode disassembler (`disasm-asq`).
- **[Multi-Instance MCP Server (`scripts/xl1200-mcp.py`)](docs/MCP_SERVER.md)** — Zero-dependency Python 3 MCP stdio server (`nix run .#mcp`) with built-in PNG screenshot encoding, `s7` evaluation over IPC, and simultaneous multi-instance control.
- **[IFEP Internals & Dynamic Overlays](docs/fep-internals-and-overlays.md)** — IFEP 328 memory map, Kernel UID matching, resident service ABI, and writing custom `.flod` commands.
- **[Troubleshooting & Live Debug Guide](docs/TROUBLESHOOTING.md)** — One-click `Bug Dump`, cross-platform `xl1200-ctl.py` (Unix sockets, Windows Named Pipes, TCP), `sample-sym` flamegraphs, and beta-tester playbook.
- **[C11 Emulator Architecture](docs/emulator/README.md)** — Core & acceleration, peripherals/backends, SDL3/`microui` GUI, `s7` scripting, snapshots, and debug IPC.
- **[Ivory & Merlin-II Hardware Reference](docs/hardware-reference/README.md)** — 7-volume hardware manual (`01`–`07`, including VME Color Graphics & FrameThrower); canonical header at [`emu/include/ivory_hw.h`](emu/include/ivory_hw.h).
- **[Developer Guide](docs/DEVELOPER_GUIDE.md)** — Hardware invariants, codebase map, and build/test workflows.
- **[Keyboard Reference](docs/KEYBOARD_REFERENCE.md)** — Symbolics 88-key SLB mapping, 9 switchable host profiles, and mouse capture controls.
- **[Genera 8.3 CD-ROM Install Guide](docs/genera-8.3-cdrom-install.md)** — Installing Genera 8.3 onto a fresh FEPFS disk (manual, via `s7` Scheme auto-installer [`scripts/run-genera-autoinstall.sh`](scripts/run-genera-autoinstall.sh), 1.2G complete patched + all-layered-products builder [`scripts/build-complete-genera-image.sh`](scripts/build-complete-genera-image.sh), and patch tape builder [`scripts/build-xl1200-patch-tape.sh`](scripts/build-xl1200-patch-tape.sh)).

---

## Repository Layout

```text
.
├── emu/                     # C11 XL1200 emulator (developed from scratch)
│   ├── src/                 # CPU core (libivory_core), Merlin-II board, devices, SDL3/microui GUI, symbolic debugger, s7 shell
│   ├── include/             # Public headers, hardware register spec, hot-reload ABI v8
│   ├── tests/               # 27 unit test suites (incl. test_framethrower_asq & test_diff_lockstep; exit 77 = SKIP without ROM) + E2E suite
│   ├── vendor/              # microui (MIT), s7 Scheme (0BSD)
│   ├── Makefile             # Native Linux/macOS + MinGW-w64 Windows cross-build & Wine CI targets
│   └── xl1200.scm.example   # Sample machine configuration
├── lisp/xl1200-emu/         # MIT-licensed Genera 8.3 XL1200-EMU system (10 files, 124 exports: IVPV & IVFB)
├── prom/                    # Clean-room XL1200 Boot PROM v1.2 (src/), IFEP 328 overlay SDK (overlays/), and diagnostic PROM (diag/)
├── tools/
│   ├── ivasm/               # Portable ANSI Common Lisp multi-arch assembler/disassembler (Ivory + FrameThrower ASQ)
│   ├── gns/                 # Portable Common Lisp Genera Network Server framework
│   ├── doc-convert/         # Symbolics .sab -> Markdown/Org/PDF converter
│   └── doc-examiner/        # McCLIM 6-pane Symbolics Document Examiner viewer
├── docs/
│   ├── assets/screenshots/  # Emulator screenshots (shared by README and static site)
│   ├── emulator/            # C11 emulator architecture, acceleration, backends, GUI & scripting
│   ├── hardware-reference/  # 7-volume hardware specs (Volumes 1–7; header in emu/include/ivory_hw.h)
│   ├── archive/plans/       # Archived completed implementation plans
│   └── *.md                 # HISTORY, ROADMAP, custom-boot-prom, ivory-assembler, TROUBLESHOOTING, guides
├── site/                    # Hugo static site (hugo.toml, content/, data/, layouts/, static/)
├── scripts/                 # Build, release, auto-install, live debug & networking scripts (see scripts/README.md)
├── .github/workflows/       # GitHub Pages (pages.yml), macOS arm64/x86_64 CI (macos-ci.yml), multi-platform tag Release CI (release.yml)
├── Makefile                 # Top-level build, test, packaging, and Hugo dev-server targets (`make help`)
├── flake.nix                # Nix packages (.#default, .#mcp, .#boot-prom, .#windows, .#linux-bundle, .#site) + dev shells
├── LICENSE                  # MIT
└── THIRD_PARTY_NOTICES.md
```

---

## License

This project's code, build scripts, website, and documentation are released under the [MIT License](LICENSE). Vendored libraries and embedded fonts retain their own licenses; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Symbolics, Genera, Ivory, MacIvory, and XL1200 are trademarks of their respective owners.
