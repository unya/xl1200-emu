# Ivory — Symbolics XL1200 Hardware Emulator

A clean-room, register-level emulator for the **Symbolics XL1200** Lisp Machine and its **Ivory Rev 4/4A** 40-bit tagged VLSI processor, written in C11. It boots unmodified Symbolics firmware starting from either physical Front End Processor (FEP) Boot PROM dumps (`115988` + `115989` or combined `rom.dump`) or the included clean-room open-source Boot PROM (`prom/`) through Genera 8.3.

The emulated platform covers the Merlin-II motherboard, Weitek W3x64 floating-point accelerator, WD33C93A SCSI-2 controller (disk, CD-ROM, SIMH tape, sparse overlays), Intel 82586 Ethernet (`libslirp` NAT and Linux TAP/veth), Signetics SCN68562 DUSCC dual serial + Intel 8237A DMAC, Mostek MK48T02 NVRAM/TOD clock, and the 1152×896 monochrome console.

![Symbolics Genera 8.3 running in ivory-xl1200](docs/assets/screenshots/genera-desktop.png)

> [!IMPORTANT]
> **No Symbolics binaries, ROMs, disk images, CD-ROM images, or manuals are included in this repository.**
> You must supply your own Boot PROM dumps and Genera media. See [Files you must supply](#files-you-must-supply).

---

## Features

- **Hot-reloadable hardware core (`libivory_core.so` / `.dll`, ABI v4)**: Stateless core shared library with frozen page-aligned state structs (`sizeof(IvoryCpu) == 4096`, `sizeof(IvoryMem) == 32768`, `sizeof(MerlinBoard) == 278528`), zero writable `.data`/`.bss`, and live reload without rebooting Genera.
- **3-tier CPU acceleration**: Portable GNU C direct-threaded loop (~65–73 MIPS), AVX-512 C page decode & PHT kernels, and an OS-independent SysV AMD64 / Windows x64 assembly fast loop (~150 MIPS on Zen 4, bit-exact lockstep).
- **SDL3 + `microui` workbench**: Passive 28 px XL1200 front-panel LED bezel, 28 px auto-hiding top menu bar, embedded 15 px / 18 px antialiased Inter font, 6 floating windows (`Machine Setup`, `Disk & Image Tools`, `Network & Serial`, 4-tab symbolic `Debug & Snapshots`, `Video Recording`, `s7 Lisp REPL`), single-button symbolic `Bug Dump` (`.zip` diagnostic archiver), and 9 switchable keyboard profiles.
- **Symbolic debugger, profiler & cross-platform IPC**: Clean-room 40-bit Ivory disassembler (`disasm`), read-only Genera symbol/stack/trap walker (`bt-sym`, `inspect`, `trap-info`), on-demand flamegraph profiler (`sample-sym`), and live `AF_UNIX` / Win32 Named Pipe / dual-stack TCP control ([`scripts/xl1200-ctl.sh`](scripts/xl1200-ctl.sh), [`scripts/xl1200-ctl.py`](scripts/xl1200-ctl.py)).
- **Clean-room Boot PROM (`prom/`) & portable CL assembler (`tools/ivasm/`)**: Open-source `IFEP promJ` Boot PROM v1.1 (`1,808` words) with 1bpp framebuffer console, 3-second interruptible countdown, interactive SCSI `0..6` boot menu (FEPFS disks + ISO-9660 CD-ROMs), and custom `.flod` overlays assembled with the standalone SBCL/ECL/CLISP `ivasm` toolchain.
- **`s7` Scheme configuration & automation**: Declarative `(define-machine ...)` files, custom menu/hotkey `(define-action ...)` entries, and cooperative `call/cc` wait tasks.
- **Storage, snapshots & disk tooling**: Sparse `.snap` saves, copy-on-write time-travel checkpoints, non-destructive `.ovl` SCSI disk overlays, and embedded/CLI `ivory-fep-convert` (FEPFS creation, offline `--extract`/`--inject`, SIMH `.tap`, and pure-C11 MacIvory raw/APM/Classic HFS hidden-volume multi-volume conversion).
- **Cross-platform**: Native Linux x86_64 and MinGW-w64 Windows x86_64 (all 16 unit test suites verified natively on Linux and under Wine).

---

## Screenshots

| Clean-Room Workbench (`Machine Setup`) | Video Recording UI (`.y4m`) |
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

With Nix installed, [`scripts/build.sh`](scripts/build.sh) sets up the toolchain and builds selectable targets:

```bash
./scripts/build.sh                   # interactive target menu
./scripts/build.sh linux --test      # local Linux binaries -> dist/linux-x86_64/ (+ 16 unit tests)
./scripts/build.sh windows --test    # Win64 cross-build + Wine tests -> dist/ivory-xl1200-windows-x86_64.zip
./scripts/build.sh linux-bundle      # self-contained Linux .tar.gz + .run (bundled ld-linux, no FUSE)
./scripts/build.sh site --serve      # generate static docs website into _site/ and preview locally
./scripts/build.sh all --test        # build all targets
```

Direct Nix and `make` commands also work:

```bash
nix build                 # result/bin/{ivory-xl1200,libivory_core.so,ivory-fep-convert}
nix build .#windows       # Windows x86_64 distribution bundle
nix build .#linux-bundle  # self-contained Linux x86_64 .tar.gz and .run
nix build .#site          # static website + documentation
nix develop               # dev shell with SDL3, libslirp, glib, zip, patchelf, makeself, python3
make -C emu -j all test   # build into emu/build/ and run 16 unit tests (exit 77 = SKIP without ROM)
make -C prom              # assemble clean-room Boot PROM (custom-rom.dump + 115988/115989) & custom-diag.flod
make -C tools/ivasm test-all  # run SBCL/ECL/CLISP, C<->CL golden & round-trip assembler suites
```

Without Nix, you need a C11 compiler (`gcc` or `clang`), GNU `make`, `pkg-config`, `SDL3`, `libslirp`, and `glib-2.0`.

---

## Quickstart

1. Launch the GUI:
   ```bash
   ./emu/build/ivory-xl1200                      # or: --config xl1200.scm
   ```
   Interactive GUI runs start **powered off** (`POWER OFF` on the front-panel LED strip).
2. Open **Machine → Configure Machine...**:
   - Under **Firmware & Memory**, browse to your Boot PROM low chip `115988-<rev>.bin` (the `115989-<rev>.bin` high chip is filled in automatically if it sits beside it; leave the high field empty for a combined 128 KiB `rom.dump`).
   - Under **Disks & SCSI**, attach your FEPFS disk image (Target 0 / `FEP7:`) and optional Genera CD-ROM (Target 4 / `CART11:`).
3. Click **Save & Power On** (or **Power On** in the top menu bar).

From the command line:

```bash
# Split Boot PROM chips (a lone --rom 115988-*.bin auto-pairs its 115989 sibling)
./emu/build/ivory-xl1200 --rom 115988-e.bin --rom-hi 115989-e.bin --autostart

# Combined 128 KiB Boot PROM image
./emu/build/ivory-xl1200 --rom rom.dump --autostart

# Headless execution (--headless, --puppet, and --script always power on immediately)
./emu/build/ivory-xl1200 --headless --rom 115988-e.bin --steps 1000000
```

Copy [`emu/xl1200.scm.example`](emu/xl1200.scm.example) to `xl1200.scm` to persist your machine identity, ROMs, SCSI targets, networking, serial ports, and custom `s7` actions:

```scheme
(define-machine
  :rom       '("115988-e.bin" "115989-e.bin")   ; or a single string: "rom.dump"
  :autostart #f                                 ; GUI starts powered off by default
  ...)
```

---

## Files You Must Supply

None of the following files are distributed with or linked from this repository:

| Asset | Expected file name(s) | Format |
| :--- | :--- | :--- |
| **Boot PROM** *(required unless using `prom/`)* | `115988-<rev>.bin` (low) + `115989-<rev>.bin` (high) | Two raw 64 KiB EPROM dumps, *or* build `prom/build/custom-rom.dump` via `make -C prom` |
| | *or* one combined image (e.g. `rom.dump`) | 128 KiB `IFEP prom` image (low chip followed by high chip) |
| **IFEP kernel / overlay** *(optional)* | any | `IFEP prom` sectioned format |
| **Genera world** *(optional)* | `*.ilod`, `*.vlod` | Ivory world load file |
| **FEP / LMFS disk images** *(optional)* | any | Raw SCSI disk image, 1,280-byte sectors |
| **Distribution CD-ROM** *(optional)* | `*.iso` | ISO 9660 image (2,048-byte sectors) |

### Optional public reference material

Developer docs in `docs/` cite public scans of Symbolics manuals and the MacIvory Support 4.2 disk image. Fetch them into git-ignored local paths with pinned SHA-256 verification ([`scripts/assets.tsv`](scripts/assets.tsv)):

```bash
scripts/fetch-assets.sh --docs        # bitsavers Symbolics PDFs -> I_Machine/, bitsavers/
scripts/fetch-assets.sh --datasheets  # XL1200 / Merlin-II / VME chip datasheets -> datasheets/
scripts/fetch-assets.sh --check       # verify sha256 of local copies (offline)
```

---

## Documentation, History & Roadmap

All documentation below is also rendered into the static GitHub Pages site (`./scripts/build.sh site --serve`):

- **[Project History](docs/HISTORY.md)** — From 2018 manual research through the Rust prototype, the clean-room C11 reboot, and notes from the agent swarm.
- **[Engineering Roadmap](docs/ROADMAP.md)** — Completed milestones (acceleration, GUI/`s7`/Windows, symbolic debugger/profiler, `ivasm` assembler, clean-room Boot PROM) and remaining next-phase plans (audio, Chaosnet/PCAP/Npcap networking, memory expansion, shared VMEbus, paravirtual `IVPV`, VME color graphics, portability/CI).
- **[Clean-Room XL1200 Boot PROM & Overlays](docs/custom-boot-prom.md)** — Building and running `prom/` (`custom-rom.dump`, split `115988`/`115989`, 3s interruptible SCSI `0..6` boot menu, 1bpp framebuffer console, and `custom-diag.flod`).
- **[Ivory Assembler & Disassembler (`tools/ivasm/`)](docs/ivory-assembler.md)** — Portable ANSI CL CLI (`SBCL`/`ECL`/`CLISP`), canonical S-expression syntax, macro kit, and `IFEP prom`/`.fep`/`.flod`/`.ibin` formats.
- **[IFEP Internals & Dynamic Overlays](docs/fep-internals-and-overlays.md)** — Clean-room IFEP 328 memory map, Kernel UID matching, resident service ABI, and writing custom `.flod` commands.
- **[Troubleshooting & Live Debug Guide](docs/TROUBLESHOOTING.md)** — One-click `Bug Dump`, cross-platform `xl1200-ctl.py` (Unix sockets, Windows Named Pipes, TCP), `sample-sym` flamegraphs, and beta-tester playbook.
- **[C11 Emulator Architecture](docs/emulator/README.md)** — Core & acceleration, peripherals/backends, SDL3/`microui` GUI, `s7` scripting, snapshots, and debug IPC.
- **[Ivory & Merlin-II Hardware Reference](docs/hardware-reference/README.md)** — 6-volume hardware manual (`01`–`06`) + canonical `ivory_hw.h`.
- **[Developer Guide](docs/DEVELOPER_GUIDE.md)** — Hardware invariants, codebase map, and build/test workflows.
- **[Keyboard Reference](docs/KEYBOARD_REFERENCE.md)** — Symbolics 88-key SLB mapping, 9 switchable host profiles, and mouse capture controls.
- **[Genera 8.3 CD-ROM Install Guide](docs/genera-8.3-cdrom-install.md)** — Installing Genera 8.3 onto a fresh FEPFS disk (manual and automated via [`scripts/install-genera-8.3-from-cdrom.sh`](scripts/install-genera-8.3-from-cdrom.sh)).

---

## Repository Layout

```text
.
├── emu/                     # Clean-room C11 XL1200 emulator
│   ├── src/                 # CPU core (libivory_core), Merlin-II board, devices, SDL3/microui GUI, symbolic debugger, s7 shell
│   ├── include/             # Public headers, hardware register spec, hot-reload ABI v4
│   ├── tests/               # 16 unit test suites (exit 77 = SKIP without ROM) + puppet & s7 E2E suites
│   ├── vendor/              # microui (MIT), s7 Scheme (0BSD)
│   ├── Makefile             # Native Linux + MinGW-w64 Windows cross-build & Wine CI targets
│   └── xl1200.scm.example   # Sample machine configuration
├── prom/                    # Clean-room open-source XL1200 Boot PROM v1.1 & IFEP 328 .flod overlay SDK
├── tools/ivasm/             # Portable ANSI Common Lisp multi-arch assembler/disassembler (SBCL/ECL/CLISP)
├── docs/
│   ├── assets/screenshots/  # Emulator screenshots (shared by README and static site)
│   ├── emulator/            # C11 emulator architecture, acceleration, backends, GUI & scripting
│   ├── hardware-reference/  # Ivory & Merlin-II hardware specs (Volumes 1–6 + ivory_hw.h)
│   └── *.md                 # HISTORY, ROADMAP, custom-boot-prom, ivory-assembler, TROUBLESHOOTING, topic plans
├── site/                    # Hugo static site (hugo.toml, content/, data/, layouts/, static/)
├── scripts/                 # build.sh, build-site.sh, fetch-assets.sh, xl1200-ctl.{sh,py}, disk/install helpers
├── .github/workflows/       # GitHub Pages static site deployment workflow
├── flake.nix                # Nix packages (.#default, .#windows, .#linux-bundle, .#site) + dev shells
├── LICENSE                  # MIT
└── THIRD_PARTY_NOTICES.md
```

---

## License

This project's code, build scripts, website, and documentation are released under the [MIT License](LICENSE). Vendored libraries and embedded fonts retain their own licenses; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Symbolics, Genera, Ivory, MacIvory, and XL1200 are trademarks of their respective owners.
