# Symbolics Genera Distribution Media, CD-ROMs & Disk Image Architecture

This document catalogs Symbolics Genera distribution media, world load formats, 1,280-byte/sector FEPFS disk geometry, SIMH `.tap` tape images, and the disk/media tools provided by the clean-room C11 XL1200 emulator (`emu/`).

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

- **Genera 8.3 System Source Tree** (`genera-original/sys.sct/`): 71 subsystems (`i-compiler/`, `i-sys/`, `sys/`, `sys2/`, `storage/`, `embedding/`, `network/`, `ifep/`, `clim/`, `clos/`, `debugger/`, etc.) serving as clean-room architectural ground truth.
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

The C11 XL1200 emulator provides both a standalone CLI (`ivory-fep-convert` from [`emu/src/fep_convert.c`](../emu/src/fep_convert.c)) and an embedded library API ([`emu/include/ivory_fep_tools.h`](../emu/include/ivory_fep_tools.h)) integrated into the `microui` Storage Workbench, `s7` Scheme scripts, `debug_ctl`, and the helper CLI [`scripts/xl1200-disk.sh`](../scripts/xl1200-disk.sh):

| Operation | Standalone CLI (`ivory-fep-convert`) | Helper Script (`scripts/xl1200-disk.sh`) |
| :--- | :--- | :--- |
| **Create Initial XL1200 FEPFS Disk** | `ivory-fep-convert --create-fepfs out.raw --size-mb 256` | `xl1200-disk.sh create work --size-mb 2048` |
| **Create Blank 1,280B Disk** | `ivory-fep-convert --create-blank out.raw --size-mb 256` | `xl1200-disk.sh create raw0 --type blank --size-mb 256` |
| **Create Blank SIMH `.tap` Tape** | `ivory-fep-convert --create-tape out.tap` | `xl1200-disk.sh create backup --type tape` |
| **Convert MacIvory `LBAL` -> XL1200 `LABL`** | `ivory-fep-convert macivory_fep0.raw xl1200_fep0.raw` | Automatic via `scripts/run-xl1200-macivory.sh` |
| **Inspect FEPFS / `.tap` / Blank Image** | `ivory-fep-convert --info image.raw` | `xl1200-disk.sh info image.raw` |
| **Batch / Multi-Disk Provisioning** | — | `xl1200-disk.sh batch scratch:512 data:2048 backup:tape` |

### Supported Boot & Storage Workflows
1. **Clean Native XL1200 Install from CD-ROM**: Provision an Initial FEPFS disk (up to 16,384 MiB sparse), boot `IFEP promJ` with `--cdrom macivory_cdrom.iso` on SCSI target 4 (`CART11:`), and run `Disk Restore` (`scripts/run-xl1200-clean.sh --install`). See [Genera 8.3 CD-ROM Install Guide](genera-8.3-cdrom-install.md).
2. **Converted MacIvory Disk Boot**: Convert a big-endian MacIvory `LBAL` disk with `ivory-fep-convert` and boot directly on target 0 (`FEP7:`) using non-destructive COW RAM or persistent `.ovl` sparse overlays (`scripts/run-xl1200-macivory.sh`).
3. **Multi-Drive & Tape Setups**: Attach up to 7 SCSI targets (`0..6`) simultaneously with per-drive `:ro`, `:rw`, or `:overlay[=<ovl>]` modes, plus live hot-attach, detach, and overlay commit-to-base (`scsi commit`).

---

## See Also

- [Boot PROM Specification](boot-rom.md)
- [Genera 8.3 CD-ROM Installation Guide](genera-8.3-cdrom-install.md)
- [MacIvory vs. XL1200 FEP Comparison](macivory-vs-xl1200-fep.md)
- [Peripherals & Backends (`docs/emulator/peripherals-and-backends.md`)](emulator/peripherals-and-backends.md)
