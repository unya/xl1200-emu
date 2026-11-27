# Ivory — Symbolics XL1200 Hardware Emulator

A clean-room, hardware-level emulator for the **Symbolics XL1200** Lisp
workstation and its **Ivory** 40-bit tagged VLSI Lisp processor, written in
C11. It runs **unmodified** Symbolics firmware starting from the physical
Front End Processor (FEP) Boot PROM: the Merlin-II motherboard, WD33C93A SCSI,
Intel 82586 Ethernet, SCN68562 DUSCC dual-channel serial + 8237A DMAC,
MK48T02 NVRAM/TOD clock, Weitek W3x64 FPA, and the 1152×896 monochrome console
are emulated at the register level.

### Highlights

- **Hot-reloadable core (ABI v4)**: Stateless `libivory_core.so` / `.dll` with frozen page-aligned state structs, zero writable `.data`/`.bss`, and live reload without losing guest state.
- **3-tier CPU acceleration**: Portable GNU C direct-threaded interpreter (`~65–73 MIPS`), AVX-512 C intrinsics, and SysV AMD64 / Win64 SEH assembly loop (`~150 MIPS` on Zen 4, bit-exact lockstep).
- **SDL3 + `microui` workbench**: Passive 28px XL1200 LED bezel, 22px auto-hiding top menu bar, floating Machine Setup / Disk & Media / Net & Serial / Debug & Checkpoints / `s7` REPL windows, and 9 switchable keyboard profiles.
- **`s7` Scheme configuration & scripting**: Declarative `(define-machine ...)` profiles, custom menu/hotkey `(define-action ...)` workflows, and cooperative `call/cc` automation.
- **Snapshots, COW checkpoints & media toolkit**: Sparse `.snap` files, copy-on-write time-travel checkpoints, sparse SCSI disk overlays with commit/reset, and embedded/CLI `ivory-fep-convert` (FEPFS, MacIvory conversion, SIMH `.tap`).
- **Cross-platform**: Native Linux and MinGW-w64 Windows (`nix build .#windows`, verified under Wine).

> [!IMPORTANT]
> This repository contains **no Symbolics software, firmware or manuals**.
> You must supply your own Boot PROM dumps and Genera media (see
> [Files you must supply](#files-you-must-supply)).

---

## Building

With Nix (recommended):

```bash
nix build                 # result/bin/ivory-xl1200, libivory_core.so, ivory-fep-convert
nix build .#windows       # Windows x86_64 distribution bundle (MinGW-w64 cross-compile)
nix develop               # dev shell: SDL3, libslirp, glib, pkg-config, hfsutils, poppler, curl
make -C emu -j all        # build into emu/build/
make -C emu test          # unit tests (tests that need a ROM print SKIP when it is absent)
make -C emu test-e2e      # puppet-driven end-to-end suite (needs the ROM)
```

Without Nix you need a C11 compiler, GNU make, `pkg-config`, SDL3, libslirp,
and glib. Windows builds can also be tested under Wine via
`nix develop .#mingw --command make -C emu TARGET_OS=windows dist-win test-win`.

## First run

1. Start the GUI:
   ```bash
   ./emu/build/ivory-xl1200                      # or: --config emu/xl1200.scm
   ```
   The machine starts **powered off** — the passive LED bezel shows `POWER OFF`.
2. Open **Machine → Configure Machine...** (**Firmware & Memory** tab) and browse
   to your Boot PROM low chip `115988-<rev>.bin`. The high chip
   `115989-<rev>.bin` is filled in automatically when it sits next to it (or
   pick it yourself; leave the high field empty for a combined image).
3. Click **Save & Power On** (or **Power On** in the top menu bar / **Machine**
   menu). The FEP banner appears on the console.

From the command line:

```bash
# Two chip dumps (low + high); a lone --rom 115988-*.bin auto-pairs its 115989 sibling
./emu/build/ivory-xl1200 --rom 115988-e.bin --rom-hi 115989-e.bin --autostart
# Combined 128 KiB image
./emu/build/ivory-xl1200 --rom rom.dump --autostart
# Headless runs (also --puppet / --script) always start immediately
./emu/build/ivory-xl1200 --headless --rom 115988-e.bin --steps 1000000
```

`--autostart` (or `:autostart #t` in the config) restores run-at-start behavior
in the GUI. See `ivory-xl1200 --help` for disks, CD-ROM, tape, networking
(`libslirp` / Linux TAP), dual serial ports, snapshots, keymaps, and the debug
IPC socket ([scripts/xl1200-ctl.sh](scripts/xl1200-ctl.sh)).

### Configuration file

Copy [emu/xl1200.scm.example](emu/xl1200.scm.example) to `xl1200.scm` and
pass `--config xl1200.scm`. It is an `s7` Scheme file; paths are resolved
relative to it. `define-machine` arguments are evaluated, so the split-ROM
list must be quoted:

```scheme
(define-machine
  :rom       '("115988-e.bin" "115989-e.bin")   ; or a string: "rom.dump"
  :autostart #f                                 ; GUI: start powered off (default)
  ...)
```

---

## Files you must supply

None of these are distributed or linked from this project.

| What | File name(s) | Format |
|---|---|---|
| **Boot PROM** (required) | `115988-<rev>.bin` (low) + `115989-<rev>.bin` (high) | Two raw EPROM dumps, 64 KiB each |
| | — or — one combined image (e.g. `rom.dump`) | 128 KiB `IFEP prom` image: the two chips concatenated, low first |
| IFEP kernel / overlay (optional) | any | `IFEP prom` sectioned format |
| Genera world (optional) | `*.ilod`, `*.vlod` | Ivory world load file |
| FEP / LMFS disk images (optional) | any | Raw SCSI disk image, 1280-byte sectors |
| Distribution CD-ROM (optional) | `*.iso` | ISO 9660 image |

## Reference material (optional)

Developer documentation in `docs/` cites public scans of Symbolics manuals
and the MacIvory Support 4.2 disk image. They are not part of the repository;
fetch them into the git-ignored paths with:

```bash
scripts/fetch-assets.sh              # everything: --docs --macivory --extract-text
scripts/fetch-assets.sh --docs       # bitsavers PDFs -> I_Machine/, bitsavers/
scripts/fetch-assets.sh --macivory   # archive.org HFS image -> docs/reference/macivory/
scripts/fetch-assets.sh --check      # verify sha256 of local copies (no network)
scripts/fetch-linux-vlm.sh           # GPL-3.0 linux-vlm reference clone (not used by emu/)
```

Every file is pinned by sha256 in [scripts/assets.tsv](scripts/assets.tsv).

---

## Repository layout

```text
.
├── emu/                     # Clean-room C11 XL1200 emulator
│   ├── src/                 # CPU core (libivory_core), Merlin-II board, devices, SDL3/microui GUI, s7 workbench
│   ├── include/             # Public headers, hardware register spec, hot-reload ABI v4
│   ├── tests/               # Unit tests (exit 77 = SKIP without ROM) + puppet & s7 E2E suites
│   ├── vendor/              # microui (MIT), s7 Scheme (0BSD)
│   ├── Makefile             # Linux native + MinGW-w64 cross-build & Wine CI targets
│   └── xl1200.scm.example   # Sample machine configuration
├── docs/
│   ├── emulator/            # C11 emulator architecture, acceleration, backends, GUI & scripting
│   ├── hardware-reference/  # Ivory & Merlin-II hardware specs (Volumes 1–6 + ivory_hw.h)
│   └── *.md                 # Developer guide, keyboard reference, Genera install & topic specs
├── scripts/                 # fetch-assets.sh, assets.tsv, fetch-linux-vlm.sh, run/ctl/disk helpers
├── .agents/                 # Development journals and worklogs
├── flake.nix                # Nix packages (.#default, .#windows) + dev shells (.#default, .#mingw)
├── ivory.hexpat, ivory.pk   # ImHex / GNU Poke patterns for 40-bit Ivory words
├── LICENSE                  # MIT
└── THIRD_PARTY_NOTICES.md
```

Git-ignored local directories (created by the fetch scripts or by you):
`I_Machine/`, `bitsavers/`, `docs/reference/macivory/`,
`docs/reference/extracted/`, `ivory-fep-roms/`, `linux-vlm/`,
`genera-original/`, `og2/`, `macivory/`, `hostfs/`.

## Documentation

- [docs/emulator/README.md](docs/emulator/README.md) — C11 emulator design: core & acceleration, peripherals/backends, GUI, `s7` scripting, and debug IPC.
- [docs/hardware-reference/README.md](docs/hardware-reference/README.md) — 6-volume Symbolics Ivory & Merlin-II XL1200 hardware reference + `ivory_hw.h`.
- [docs/DEVELOPER_GUIDE.md](docs/DEVELOPER_GUIDE.md) — developer master guide, verified hardware invariants, codebase map, and build/test workflow.
- [docs/architecture.md](docs/architecture.md) — system overview, XL1200 memory map, and full documentation index.
- [docs/KEYBOARD_REFERENCE.md](docs/KEYBOARD_REFERENCE.md) — Symbolics 88-key SLB mapping, 9 switchable keymap profiles, and GUI/mouse capture controls.
- [docs/genera-8.3-cdrom-install.md](docs/genera-8.3-cdrom-install.md) — installing Genera 8.3 from distribution CD-ROM onto a fresh FEPFS disk.
- [AGENTS.md](AGENTS.md) and [emu/AGENTS.md](emu/AGENTS.md) — repository conventions and clean-room rules.

## License

The project's own code and documentation are released under the
[MIT License](LICENSE). Vendored libraries keep their own licenses; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Symbolics, Genera, Ivory,
MacIvory and XL1200 are names of their respective owners.
