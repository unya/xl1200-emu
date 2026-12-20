# Symbolics Genera Distribution Media, CD-ROMs & Disk Image Architecture

This document catalogs Symbolics Genera distribution media, world load formats, 1,280-byte/sector FEPFS disk geometry, SIMH `.tap` tape images, and the disk/media tools provided by the from-scratch C11 XL1200 emulator (`emu/`).

> [!NOTE]
> **Local-Only Media Policy**: All Symbolics distribution trees, world images, ROM dumps, and disk/CD-ROM images (`genera-original/`, `macivory/`, `ivory-fep-roms/`, `docs/reference/macivory/`) are git-ignored local-only files. Fetch publicly archived reference assets with `scripts/fetch-assets.sh` or supply your own media locally; never commit third-party media into the repository.

---

## 1. Overview of Genera Release Tiers

| Tier / Platform | Primary Operating System | World Load Format | Target Hardware Architecture |
| :--- | :--- | :---: | :--- |
| **Standalone Ivory** | Genera 8.0 – 8.3 | `.ilod` | Physical XL400, XL1200, XL1201, NXP1000 |
| **MacIvory** | Genera 8.0 – 8.3 (Macintosh Host) | `.ilod` (Delivery / Full) | NuBus coprocessor boards (Models 1, 2, 3) |
| **UX Family** | Genera 8.0 – 8.3 (Unix Host) | `.ilod` (UX Delivery) | SGI / Sun VME coprocessor boards (UX400, UX1200) |
| **3600 Family** | Genera 7.x – 8.3 | `.load` | 3600, 3620, 3640, 3650, 3670 (TTL / L-machine) |
| **OpenGenera (VLM)** | Genera 8.5 (Unix Life-Support) | `.vlod` / `.vlmf` | DEC Alpha OSF/1, Linux x86_64 VLM |

---

## 2. Genera 8.3 "All Platforms" CD-ROM (P.N. 995854)

The master release of Genera 8.3 for physical hardware shipped on an ISO 9660 CD-ROM:

- **Part Number**: `P.N. 995854`
- **Title**: *Genera 8.3 Distribution Worlds, Sources, and Bundled Products, all platforms, 1 CD*
- **Media Type**: ISO 9660 CD-ROM (2,048 bytes/sector; attached on SCSI target 4 / `CART11:` in the XL1200 emulator)

### 2.1 CD-ROM File Manifest
As documented in the *Genera 8.3 Software Installation Guide for XL Family Machines* (Bitsavers):

```text
1. Ivory Architecture World Loads (.ilod):
   - Netboot-Core-from-Genera-8-3.ilod.1      269 records   (Minimal netboot kernel)
   - Genera-8-3.ilod.1                     44,402 records   (Full Genera 8.3 desktop)
   - Genera-8-3-UX-Delivery.ilod.1         19,325 records   (UX Unix coprocessor runtime)
   - Genera-8-3-MacIvory-Delivery.ilod.1   18,367 records   (Macintosh NuBus runtime)

2. 3600 Architecture World Loads (.load):
   - Netboot-Core-from-Genera-8-3.load.1      161 records
   - Genera-8-3.load.1                     38,367 records

3. System Sources & Trees:
   - sys:site; directory templates, complete SYS: sources, fonts, Concordia docs

4. Layered Products (Binaries & Sources):
   - Symbolics C, Fortran, Pascal, Color graphics system

5. Firmware & Life-Support Software:
   - 3600 microcode, Ivory FEP kernel & .flod overlays, MacIvory & UX host support
```

---

## 3. Local Reference Media Layout (Git-Ignored)

Developers working with local Symbolics assets typically organize them under the following git-ignored paths:

- **Genera 8.3 System Source Tree** (`genera-original/sys.sct/`): 71 subsystems (`i-compiler/`, `i-sys/`, `sys/`, `sys2/`, `storage/`, `embedding/`, `network/`, `ifep/`, `clim/`, `clos/`, `debugger/`, etc.) serving as architectural ground truth.
- **Genera 8.3 World Images** (`genera-original/worlds/`):
  - `genera_8_3.ilod` (56,834,560 bytes) — Full Genera 8.3 world
  - `genera_8_3_maci_delivery.ilod` (23,509,760 bytes) — MacIvory delivery world
  - `genera_8_3_ux_delivery.ilod` (24,736,000 bytes) — UX delivery world
  - `color_from_genera_8_3.ilod` (20,928,000 bytes) — Color graphics world
  - `netboot_core_genera_8_3.ilod` (344,320 bytes) — Netboot core world
- **Genera 8.3 IFEP Binaries** (`genera-original/sys.sct/ifep/`): `i328-kernel.fep` (247,040 B), `i325-bol.fep` (390,400 B), and `.flod` overlays (`i328-{debug,disk,loaders,lisp,tests,info}.flod`).
- **Sun UX Support Sources** (`genera-original/sun/sun-ux-support/src/`): Reference `fepfs.c` / `fepfs.h` documenting the 1,280-byte FEPFS on-disk structure.
- **MacIvory Media & Support 4.2** (`macivory/` and `docs/reference/macivory/`):
  - `macivory/macivory_cdrom.iso`: Bootable Genera 8.3 ISO 9660 CD-ROM image.
  - `macivory/macivory_fep0.raw` / `macivory/MacIvory_Virginal_9GB.img`: Raw big-endian (`LBAL`) MacIvory FEPFS disk images.
  - `docs/reference/macivory/fep/` (`Device-PROM`, `IFEP-Kernel`) and `docs/reference/macivory/substrate/` (recovered C bootloader sources).
- **OpenGenera 2.0 / Genera 8.5 Public Archives**: Archived on Internet Archive (`OpenGenera`, `SymblicsOpenGenera`) and Loomcom (`archives.loomcom.com/genera/`) for reference (`sys.sct/`).

---

## 4. Physical Disk & Tape Formats

### 4.1 1,280-Byte Sector Mathematics
Physical Ivory disk controllers (WD33C93A SCSI and Merlin ESDI) format disks with **1,280-byte sectors** rather than 512-byte PC sectors:

- 1 Lisp Machine page = **256 words**
- 1 Ivory word = **40 bits** (5 bytes on media)
- $\text{Sector Size} = 256 \times 5 = 1280\text{ bytes}$

Every disk sector holds exactly one physical memory page. On real hardware (or BlueSCSI / ZuluSCSI with `SectorSize = 1280`), `dd if=/dev/sgN of=disk.raw bs=1280` produces an exact 1:1 image.

### 4.2 Symbolics FEPFS On-Disk Structure
An XL1200 Initial FEPFS disk image (`LABL` little-endian) contains:
- **Blocks `0..63`**: 64 redundant copies of the **`LABL`** disk label (geometry `cyl x heads x ppt`, `root_directory_dpn` at word 48, `diagnostic_dpn` at word 52, `fep_dpn` kernel pointer at word 53).
- **Block `64`**: **`FEPD`** root directory block pointing to bootstrap **`FEPF`** file headers: `ROOT-DIRECTORY`, `DISK-LABEL`, `BAD-BLOCKS`, `FREE-PAGES`, `SEQUENCE-NUMBER`, and `DIAGNOSTIC`.
- **Blocks `65..128`**: 64-page diagnostic area, followed by the `FREE-PAGES` allocation bitmap, `SEQUENCE-NUMBER` page, and bootstrap `FEPF` headers.
- Once installed via `Disk Restore`, the partition holds `kernel.fep`, `.flod` overlays, `boot.boot`, paging files (`PAGE`), and LMFS worlds (`Genera-8-3.ilod`).

### 4.3 SIMH `.tap` Sequential Tape Format
SCSI sequential tape targets (`--scsi-tape <id>:<path>[:ro|:rw]`) use standard little-endian **SIMH `.tap`** containers:
- Each data record is framed by a 4-byte LE byte-length header and matching 4-byte LE trailer (payload padded to an even byte count).
- `0x00000000` = tape filemark (EOF), `0xFFFFFFFE` = erase gap, `0xFFFFFFFF` = End of Medium (EOM).

---

## 5. Emulator Storage & Media Tooling (`emu/`)

The C11 XL1200 emulator provides both a standalone CLI (`ivory-fep-convert` from [`emu/src/shell/fep_convert.c`](../emu/src/shell/fep_convert.c)) and an embedded library API ([`emu/include/ivory_fep_tools.h`](../emu/include/ivory_fep_tools.h)) integrated into the `microui` Storage Workbench, `s7` Scheme scripts, `debug_ctl`, and the helper CLI [`scripts/xl1200-disk.sh`](../scripts/xl1200-disk.sh):

| Operation | Standalone CLI (`ivory-fep-convert`) | Helper Script (`scripts/xl1200-disk.sh`) |
| :--- | :--- | :--- |
| **Create Initial XL1200 FEPFS Disk** | `ivory-fep-convert --create-fepfs out.raw --size-mb 256` | `xl1200-disk.sh create work --size-mb 2048` |
| **Create Blank 1,280B Disk** | `ivory-fep-convert --create-blank out.raw --size-mb 256` | `xl1200-disk.sh create raw0 --type blank --size-mb 256` |
| **Create Blank SIMH `.tap` Tape** | `ivory-fep-convert --create-tape out.tap` | `xl1200-disk.sh create backup --type tape` |
| **Convert MacIvory `LBAL` -> XL1200 `LABL`** | `ivory-fep-convert macivory_fep0.raw xl1200_fep0.raw` | Automatic via `scripts/run-xl1200-macivory.sh` |
| **Inspect FEPFS / `.tap` / Blank Image** | `ivory-fep-convert --info image.raw` | `xl1200-disk.sh info image.raw` |
| **Inject / Extract FEPFS File (Binary or LispM Text)** | `ivory-fep-convert --inject [--text] disk.raw host.file NAME TYPE [ver]`<br>`ivory-fep-convert --extract [--text] disk.raw NAME out.file [TYPE] [ver]` | — |
| **Build Genera Distribution `.TAPE`** | `ivory-fep-convert --create-dist-tape manifest.tsv PATCHES.TAPE [--title "..."]` | `scripts/build-xl1200-patch-tape.sh` |
| **Wrap `.TAPE` into SIMH `.tap`** | `ivory-fep-convert --wrap-simh-tap PATCHES.TAPE patches.tap [--record-bytes 8192]` | `scripts/build-xl1200-patch-tape.sh --simh-tap` |
| **Batch / Multi-Disk Provisioning** | — | `xl1200-disk.sh batch scratch:512 data:2048 backup:tape` |

`--text` on `--inject` / `--extract` applies Genera's exact 6-byte `si:*unix-translation-table*` mapping (`0x0A <-> 0x8D`, `0x09 <-> 0x89`, `0x08 <-> 0x88`, `0x0C <-> 0x8C`, `0x0D <-> 0x8A`, `0x7F <-> 0x87`) while preserving all embedded LispM bytes (such as `0x1C` `<=` and `0x1D` `>=`) verbatim. `--create-dist-tape` consumes a 4-column TSV manifest (`<logical_path>\t<host_path>\t<mode>\t<system_name>`, where `<mode>` is `text`, `bin`/`bin8`, or `bin16`) and emits an uncompressed Genera Release 7/8 `EMBEDDED-LENGTH-STREAM VERSION 1` distribution volume compatible with `Restore Distribution`.

### Supported Boot & Storage Workflows
1. **Clean Native XL1200 Install from CD-ROM**: Provision an Initial FEPFS disk (up to 16,384 MiB sparse), boot `IFEP promJ` with `--cdrom macivory_cdrom.iso` on SCSI target 4 (`CART11:`), and run `Disk Restore` (`scripts/run-xl1200-clean.sh --install`). See [Genera 8.3 CD-ROM Install Guide](genera-8.3-cdrom-install.md).
2. **Converted MacIvory Disk Boot**: Convert a big-endian MacIvory `LBAL` disk with `ivory-fep-convert` and boot directly on target 0 (`FEP7:`) using non-destructive COW RAM or persistent `.ovl` sparse overlays (`scripts/run-xl1200-macivory.sh`).
3. **Multi-Drive & Tape Setups**: Attach up to 7 SCSI targets (`0..6`) simultaneously with per-drive `:ro`, `:rw`, or `:overlay[=<ovl>]` modes, plus live hot-attach, detach, and overlay commit-to-base (`scsi commit`).

---

## 6. Genera 8.3 `XL1200-EMU` & Curated Patch Distribution Workflow

The repeatable builder [`scripts/build-xl1200-patch-tape.sh`](../scripts/build-xl1200-patch-tape.sh) packages the MIT-licensed [`lisp/xl1200-emu/`](../lisp/xl1200-emu/) emulator support system together with curated community Genera 8.3 patches (cloned at pinned commits into git-ignored `patches/external/`) into an authentic 4-system Genera Distribution `.TAPE`, an optional 8,192-byte SIMH `.tap` image, and an optional standalone or injected FEPFS disk image.

### 6.1 Included SCT Systems

| System | Contents | Installed by Default |
| :--- | :--- | :---: |
| **`XL1200-EMU`** | MIT-licensed `IVPV` paravirtualized idle-yield driver (`#x10000000`), Univision probe, warm-boot init, and `Show Emulator Status` / `Set Emulator Idle Yield` commands (`SYS:XL1200-EMU;`). | Yes (also standalone via `--emu-only`) |
| **`XL1200-PATCHES`** | `LOADER.LISP`, Tier 1 fixes (`y2k-fix`, `comm-chip-hung-fix`, `fepfs-patch`, `copy-world-patch`, `newer-ftp-patch`, `pw-disable-patch`), safe Tier 2 patches (`show-file-with-line-numbers`, `tape-simulation`, `tape-spec-patch`, SCT-wrapped `y2k-parser`), and reference examples under `SYS:XL1200-PATCHES;EXAMPLES;`. | Yes |
| **`XL1200-XLIB-PATCHES`** | Optional X11/CLX patches (`xlib-patch`, `set-x-kb-map`). | Opt-in (`:xlib t`) |
| **`XL1200-BIG-LMFS-PATCH`** | Optional large-LMFS patch (`big-lmfs-file-patch`). | Opt-in (`:big-lmfs t`) |

### 6.2 Building the Distribution Media

```bash
# Build ivory-fep-convert first (if not already built)
nix develop --command make -C emu build/ivory-fep-convert

# 1. Full 4-system tape + standalone 4 MiB FEP8: sidecar disk + SIMH .tap
./scripts/build-xl1200-patch-tape.sh \
  --create-fep-disk patches/build/patches-fep.raw \
  --simh-tap patches/build/patches.tap

# 2. Offline rebuild when patches/external/ is already cloned
./scripts/build-xl1200-patch-tape.sh --no-fetch \
  --inject-disk emu/disks/xl1200-sys.raw

# 3. Standalone MIT-only tape (XL1200-EMU only; no external repositories required)
./scripts/build-xl1200-patch-tape.sh --emu-only \
  --create-fep-disk patches/build/emu-fep.raw
```

`--out-dir` defaults to `patches/build/` and writes `PATCHES.TAPE` and `INSTPTCH.LISP` (plus `LOADER.LISP` for full builds). Passing `--create-fep-disk` (with optional `--fep-size-mb <N>`, default `4`) or `--inject-disk` injects `PATCHES.TAPE.1` (binary) and `INSTPTCH.LISP.1` (`--text`) directly onto the target FEPFS filesystem.

### 6.3 Installing Inside Genera 8.3

#### Option A: Zero-Prompt One-Liner (FEPFS Disk)
Boot Genera with the patches injected into `FEP7:` (or attach `patches-fep.raw` on SCSI target 1 as `FEP8:`), then evaluate in a Lisp Listener:

```lisp
;; If injected into boot disk FEP7:
(load "FEP7:>INSTPTCH.LISP")

;; Or if attached as a sidecar FEPFS disk on SCSI target 1 (FEP8:):
(load "FEP8:>INSTPTCH.LISP")
```

`INSTPTCH.LISP` automatically detects its `FEPn:` host, opens `PATCHES.TAPE` via `dis::open-input-distribution-tape-access-path` without prompting, restores all files into `SYS:SITE;`, `SYS:XL1200-EMU;`, and `SYS:XL1200-PATCHES;` (creating missing directories and skipping already-present versions), compiles and loads `XL1200-Emu` first (immediately enabling `IVPV` idle yield), and loads Tier 1 + safe Tier 2 patches in dependency order.

To enable optional systems afterward or persist the patched world:

```lisp
(xl1200-patches:install :emu nil :patches nil :xlib t)
(xl1200-patches:install :emu nil :patches nil :big-lmfs t)
```

Then in the Genera Command Processor:

```text
Show Emulator Status
Save World Incremental FEP7:>Inc-Patched.ilod
```

#### Option B: Native `Restore Distribution` (Disk or SIMH `.tap`)
Because `PATCHES.TAPE` and `patches.tap` use Genera's native Release 7/8 `EMBEDDED-LENGTH-STREAM` format, you can also restore them interactively from the Command Processor:

```text
;; From a FEPFS file (enter FEP7:>PATCHES.TAPE or FEP8:>PATCHES.TAPE when prompted):
Restore Distribution :Use Disk Yes :Menu Yes

;; Or from a SIMH .tap attached via --scsi-tape 5:patches/build/patches.tap:
Restore Distribution :Use Disk No :Menu Yes
```

Once restored, run `(load "SYS:XL1200-PATCHES;LOADER.LISP")` followed by `(xl1200-patches:install)`.

### 6.4 Binary Re-Export with `Distribute Systems`
After compiling all systems inside Genera, you can generate a Genera-authored binary+source distribution volume containing fresh `.IBIN` binaries (see [Making a Genera 8.3 Distribution Tape](genera-distribution-tape-guide.md) for the full step-by-step interactive Genera walkthrough):

```lisp
;; Writes a disk-backed distribution tape (or pass :use-disk nil for SCSI tape):
(xl1200-patches:export-binary-distribution)
```

Or run the standard Command Processor command directly:

```text
Distribute Systems XL1200-Emu, XL1200-Patches, XL1200-Xlib-Patches, XL1200-Big-LMFS-Patch :Default Version Newest :Use Disk Yes :File Types Both
```

---

## See Also

- [Boot PROM Specification](boot-rom.md)
- [Making a Genera 8.3 Distribution Tape](genera-distribution-tape-guide.md)
- [Genera 8.3 CD-ROM Installation Guide](genera-8.3-cdrom-install.md)
- [S-Graphics / S-Products Install Media & Documentation Handoff](s-graphics-media-handoff.md)
- [MacIvory vs. XL1200 FEP Comparison](macivory-vs-xl1200-fep.md)
- [Peripherals & Backends (`docs/emulator/peripherals-and-backends.md`)](emulator/peripherals-and-backends.md)
