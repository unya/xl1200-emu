# Ivory — Symbolics XL1200 Hardware Emulator

A clean-room, hardware-level emulator for the **Symbolics XL1200** Lisp
workstation and its **Ivory** 40-bit tagged VLSI Lisp processor, written in
C11. It runs **unmodified** Symbolics firmware starting from the physical
Front End Processor (FEP) Boot PROM: the Merlin motherboard, WD33C93 SCSI,
Intel 82586 Ethernet, SCN26562/68562 DUSCC serial, MK48T02 NVRAM and the 1152×896
monochrome console are emulated at the register level.

> [!IMPORTANT]
> This repository contains **no Symbolics software, firmware or manuals**.
> You must supply your own Boot PROM dumps and Genera media (see
> [Files you must supply](#files-you-must-supply)).

---

## Building

With Nix (recommended):

```bash
nix build                 # result/bin/ivory-xl1200, libivory_core.so, ivory-fep-convert
nix develop               # dev shell: SDL3, libslirp, glib, pkg-config, hfsutils, poppler, curl
make -C emu -j all        # build into emu/build/
make -C emu test          # unit tests (tests that need a ROM print SKIP when it is absent)
make -C emu test-e2e      # puppet-driven end-to-end suite (needs the ROM)
```

Without Nix you need a C11 compiler, GNU make, `pkg-config`, SDL3, libslirp
and glib. A Windows build is available via `nix build .#windows`
(MinGW-w64 cross-compile).

## First run

1. Start the GUI:
   ```bash
   ./emu/build/ivory-xl1200                      # or: --config emu/xl1200.scm
   ```
   The machine starts **powered off** — the status bar shows `POWER OFF`.
2. Open **Machine Setup → Firmware & Memory** and browse to your Boot PROM
   low chip `115988-<rev>.bin`. The high chip `115989-<rev>.bin` is filled in
   automatically when it sits next to it (or pick it yourself; leave the high
   field empty for a combined image).
3. Click **Save & Power On** (or **Power On** in the menubar / Machine menu).
   The FEP banner should appear on the console.

From the command line:

```bash
# Two chip dumps (low + high); a lone --rom 115988-*.bin auto-pairs its 115989 sibling
./emu/build/ivory-xl1200 --rom 115988-e.bin --rom-hi 115989-e.bin --autostart
# Combined 128 KiB image
./emu/build/ivory-xl1200 --rom rom.dump --autostart
# Headless runs (also --puppet / --script) always start immediately
./emu/build/ivory-xl1200 --headless --rom 115988-e.bin --steps 1000000
```

`--autostart` (or `:autostart #t` in the config) restores the old
run-at-start behavior in the GUI. See `ivory-xl1200 --help` for disks,
CD-ROM, networking, serial ports, snapshots and the debug IPC socket
([scripts/xl1200-ctl.sh](scripts/xl1200-ctl.sh)).

### Configuration file

Copy [emu/xl1200.scm.example](emu/xl1200.scm.example) to `xl1200.scm` and
pass `--config xl1200.scm`. It is an s7 Scheme file; paths are resolved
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
│   ├── src/                 # CPU core (libivory_core.so), Merlin board, devices, SDL3 GUI, s7 workbench
│   ├── include/             # Public headers and hot-reload core API
│   ├── tests/               # Unit tests + puppet E2E suite
│   ├── vendor/              # microui (MIT), s7 Scheme (0BSD)
│   ├── Makefile
│   └── xl1200.scm.example   # Sample machine configuration
├── docs/                    # Architecture & reverse-engineering notes (start with DEVELOPER_GUIDE.md)
├── scripts/                 # fetch-assets.sh, assets.tsv, fetch-linux-vlm.sh, run/ctl/disk helpers
├── .agents/                 # Development journals, worklogs and todos
├── flake.nix                # Nix package + dev shell
├── ivory.hexpat, ivory.pk   # ImHex / GNU Poke patterns for 40-bit Ivory words
├── LICENSE                  # MIT
└── THIRD_PARTY_NOTICES.md
```

Git-ignored local directories (created by the fetch scripts or by you):
`I_Machine/`, `bitsavers/`, `docs/reference/macivory/`,
`docs/reference/extracted/`, `ivory-fep-roms/`, `linux-vlm/`,
`genera-original/`, `og2/`, `macivory/`, `hostfs/`.

## Documentation

- [docs/DEVELOPER_GUIDE.md](docs/DEVELOPER_GUIDE.md) — word format, PROM
  packing, instruction-stream invariants, memory maps, life-support channels.
- [docs/architecture.md](docs/architecture.md) — index of subsystem specs.
- [AGENTS.md](AGENTS.md) and [emu/AGENTS.md](emu/AGENTS.md) — repository
  conventions and clean-room rules.

## License

The project's own code and documentation are released under the
[MIT License](LICENSE). Vendored libraries keep their own licenses; see
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Symbolics, Genera, Ivory,
MacIvory and XL1200 are names of their respective owners.
