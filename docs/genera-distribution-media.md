# Symbolics Genera Distribution Media, CD-ROMs & Disk Image Architecture

This document catalogs known distribution media, CD-ROM images, world load formats, and disk image specifications for Symbolics Genera (specifically Genera 8.3 and Genera 8.5 / OpenGenera 2.0), providing technical specifications for emulation, data recovery, and bootloader integration in `xl1200-emu`.

---

## 1. Overview of Genera Release Tiers

Symbolics Genera software exists in several distinct packaging tiers across hardware generations:

| Tier / Platform | Primary Operating System | World Load Format | Target Hardware Architecture |
|:---|:---|:---:|:---|
| **Standalone Ivory** | Genera 8.0 – 8.3 | `.ilod` | Physical XL400, XL1200, XL1201, NXP1000 |
| **MacIvory** | Genera 8.0 – 8.3 (Macintosh Host) | `.ilod` (Delivery / Full) | NuBus coprocessor boards (Models 1, 2, 3) |
| **UX Family** | Genera 8.0 – 8.3 (Unix Host) | `.ilod` (UX Delivery) | SGI / Sun VME coprocessor boards (UX400, UX1200) |
| **3600 Family** | Genera 7.x – 8.3 | `.load` | 3600, 3620, 3640, 3650, 3670 (TTL / L-machine) |
| **OpenGenera (VLM)** | Genera 8.5 (Unix Life-Support) | `.vlod` / `.vlmf` | DEC Alpha OSF/1, Linux x86_64 emulator |

---

## 2. Genera 8.3 "All Platforms" CD-ROM (P.N. 995854)

The definitive release of Genera 8.3 for physical hardware was shipped on a single master distribution CD-ROM:

> **Part Number**: `P.N. 995854`  
> **Title**: *Genera 8.3 Distribution Worlds, Sources, and Bundled Products, all platforms, 1 CD*  
> **Media Type**: ISO 9660 CD-ROM (Single-speed / standard optical filesystem)

### 2.1 CD-ROM File Manifest
As documented in the official *Genera 8.3 Software Installation Guide for XL Family Machines* (Bitsavers / Internet Archive ID `bitsavers_symbolicssa8.3SoftwareInstallationGuideforXLFamily_501375`):

```text
================================================================================
Genera 8.3 Distribution Media Manifest (P.N. 995854)
================================================================================

1. Ivory Architecture World Loads (.ilod):
   - Netboot-Core-from-Genera-8-3.ilod.1      269 records   (Minimal netboot kernel)
   - Genera-8-3.ilod.1                     44,402 records   (Full Genera 8.3 desktop)
   - Genera-8-3-UX-Delivery.ilod.1         19,325 records   (UX Unix coprocessor runtime)
   - Genera-8-3-MacIvory-Delivery.ilod.1   18,367 records   (Macintosh NuBus runtime)

2. 3600 Architecture World Loads (.load):
   - Netboot-Core-from-Genera-8-3.load.1      161 records   (3600 netboot kernel)
   - Genera-8-3.load.1                     38,367 records   (Full 3600 Genera 8.3)

3. System Sources & Trees:
   - sys:site; directory templates          260 LMFS records
   - Complete Genera 8.3 system sources (SYS: directory)
   - Fonts library, documentation books, Concordia sources

4. Layered Products (Binaries & Sources):
   - Symbolics C Compiler & Runtime
   - Symbolics Fortran
   - Symbolics Pascal
   - Symbolics Color graphics system (Requires license key)

5. Firmware & Life-Support Software:
   - 3600 Family microcode images
   - Ivory FEP Kernel (>I330-kernel.fep) and Flod overlays
   - MacIvory Macintosh support software & NuBus drivers
   - UX UNIX daemon software (life-support)
```

### 2.2 Public Availability & Preservation Status
- **Documentation**: All official installation guides (for XL, 3600, UX, NXP1000, and MacIvory) are publicly scanned and preserved on [Bitsavers](http://www.bitsavers.org/bits/Symbolics/) and the [Internet Archive](https://archive.org/).
- **ISO Image**: The raw CD-ROM ISO image is held in private vintage computing collections (e.g. VCFed and Lisp Machine preservation rings) and is not hosted on public unauthenticated servers due to copyright claims actively maintained by Symbolics Technologies (David K. Schmidt).

---

## 3. OpenGenera 2.0 / Genera 8.5 Online Mirrors

While the physical Genera 8.3 CD-ROM is held privately, its direct architectural successor—**OpenGenera 2.0 (Genera 8.5)**—is publicly available in complete form across multiple online repositories:

### 3.1 Primary Mirrors

1. **Internet Archive (`OpenGenera`)**:
   - **URI**: `https://archive.org/details/OpenGenera`
   - **`genera2_0.iso`** (350,838,784 bytes): ISO 9660 installation image containing the DEC Alpha OSF/1 VLM runtime and Genera 8.5 world.
   - **`genera-8-18.zip`** (299,151 bytes): Cumulative maintenance patch 8.18.
2. **Internet Archive (`SymblicsOpenGenera`)**:
   - **URI**: `https://archive.org/details/SymblicsOpenGenera`
   - **`opengenera2.tar.bz2`** (206,213,430 bytes): Complete OpenGenera 2.0 distribution tree.
3. **Loomcom Archives (`archives.loomcom.com`)**:
   - **URI**: `https://archives.loomcom.com/genera/`
   - **`worlds/Genera-8-5.vlod`** (54,804,480 bytes): Unpatched Genera 8.5 VLM world.
   - **`worlds/Genera-8-5-xlib-patched.vlod`** (55,623,680 bytes): Xlib-patched VLM world.
   - **`var_lib_symbolics.tar.gz`** (57,752,783 bytes): Standard `/var/lib/symbolics` root filesystem.
   - **`symbolics/sys.sct/`**: Complete extracted Common Lisp system source tree (thousands of source files including `compiler/`, `i-compiler/`, `clim/`, `clos/`, `flavor/`, `netboot/`).
4. **Unlambda Archive (`unlambda.com`)**:
   - **URI**: `https://unlambda.com/download/genera/`
   - Hosts `Genera-8-5.vlod`, `snap3.tar.gz`, `snap4.tar.gz`, and Linux VLM wrappers.

### 3.2 Local Genera 8.3 System Distribution in Workspace
The complete, canonical release tree for Genera 8.3 is available directly within this repository:
- **Location**: [`genera-original/sys.sct/`](file:///home/pl/projects/ivory/genera-original/sys.sct/)
- **Contents**: 71 complete system subsystems (e.g. `i-compiler/`, `i-sys/`, `sys/`, `sys2/`, `storage/`, `embedding/`, `network/`, `ifep/`, `clim/`, `clos/`, `debugger/`).
- **Purpose**: Ground truth for physical Ivory instruction semantics, internal registers, motherboard drivers, compiler backend, and life-support protocols.

### 3.3 Genera 8.3 World Images (`genera-original/worlds/`)
The repository includes authentic compiled Genera 8.3 world images:
- **[`genera-original/worlds/genera_8_3.ilod`](file:///home/pl/projects/ivory/genera-original/worlds/genera_8_3.ilod)** (56,834,560 bytes): Full Genera 8.3 system world image.
- **[`genera-original/worlds/genera_8_3_maci_delivery.ilod`](file:///home/pl/projects/ivory/genera-original/worlds/genera_8_3_maci_delivery.ilod)** (23,509,760 bytes): MacIvory delivery world image.
- **[`genera-original/worlds/genera_8_3_ux_delivery.ilod`](file:///home/pl/projects/ivory/genera-original/worlds/genera_8_3_ux_delivery.ilod)** (24,736,000 bytes): Solstice / UX400 / UX1200 delivery world image.
- **[`genera-original/worlds/color_from_genera_8_3.ilod`](file:///home/pl/projects/ivory/genera-original/worlds/color_from_genera_8_3.ilod)** (20,928,000 bytes): Color graphics system world image.
- **[`genera-original/worlds/netboot_core_genera_8_3.ilod`](file:///home/pl/projects/ivory/genera-original/worlds/netboot_core_genera_8_3.ilod)** (344,320 bytes): Minimal netboot core world.
- Accompanying `.load` descriptors: `genera_8_3.load` and `netboot_core_genera_8_3.load`.

### 3.4 MacIvory Virginal 9GB Disk Image
- **Location**: [`macivory/MacIvory_Virginal_9GB.img`](file:///home/pl/projects/ivory/macivory/MacIvory_Virginal_9GB.img) (9,105,018,880 bytes / 8.5 GiB).
- **Format**: Raw disk image containing clean, uncorrupted FEP partition, Genera 8.3 paging partitions, and file system worlds for MacIvory Model 1/2/3 systems.

### 3.5 Genera 8.3 IFEP Binaries (`genera-original/sys.sct/ifep/`)
- **`i328-kernel.fep`** (247,040 bytes): Canonical compiled FEP kernel version 328.
- **`i325-bol.fep`** (390,400 bytes): Boot and offline loader.
- **Loadable FEP Overlays (`.flod`)**:
  - `i328-debug.flod` (106,088 bytes): Interactive FEP debugger.
  - `i328-disk.flod` (60,596 bytes): FEP disk partition and format drivers.
  - `i328-loaders.flod` (57,125 bytes): World image and band loaders.
  - `i328-lisp.flod` (22,212 bytes): Lisp system boot hooks.
  - `i328-tests.flod` (14,843 bytes): Hardware diagnostic and memory test suite.
  - `i328-info.flod` (14,289 bytes): Hardware identification and environment display.

### 3.6 Sun UX400/UX1200 Support Software (`genera-original/sun/sun-ux-support/`)
- **Unix Life Support Sources**: [`genera-original/sun/sun-ux-support/src/`](file:///home/pl/projects/ivory/genera-original/sun/sun-ux-support/src/)
  - C sources for host life support: `embed.c`, `embed.h`, `fepfs.c`, `fepfs.h`, `genera.c`, `map.c`, `ivory_embed.c`, `ivory_disk.c`, `ivory_network.c`, `if_emb.c`, etc.
- **Host Binaries**: Sun-3 and Sun-4 utilities for FEP file manipulation (`show-fep-directory`, `create-fep-partition`, `write-fep-file`, `read-fep-file`, `install-fep-kernel`, `ivory-life`).
- **Font Library**: Full BDF fonts in [`genera-original/sun/sun-ux-support/fonts/`](file:///home/pl/projects/ivory/genera-original/sun/sun-ux-support/fonts/).

---

## 4. Recovered MacIvory Support 4.2 C Bootloader Sources

From the public Internet Archive disk image `mac-ivory-support-4-2.img` (`https://archive.org/details/mac-ivory-support-4-2.img`), we extracted the original Symbolics C source code written to boot and manage Ivory hardware:

- **Location in Repo**: [`docs/reference/macivory/substrate/`](file:///home/pl/projects/ivory/docs/reference/macivory/substrate/)
- **Core Architecture Files**:
  - `Hardware-Init.c`: NuBus address decoding, hardware register configuration, and power-on diagnostics for Ivory models 1, 2, and 3.
  - `Ivory.c` & `Ivory.h`: Low-level processor control: reset sequencing, run/stop control, interrupt dispatch, and bus fault handling.
  - `Cold-Load.c`: Cold-load memory initialization and FEP communication handshake.
  - `embed.c` & `embed.h`: The standard Symbolics Embedded Life-Support protocol (`embCommunicationArea`), defining host-to-Ivory queues.
  - `MacIvory-SCSI-Channel.c` & `MacIvory-SCSI-Manager.c`: Host-assisted SCSI channel implementation.
  - `net-init.c` & `net-life.c`: Ethernet driver and packet queue implementation.
- **Recovered Binary FEP Images**: [`docs/reference/macivory/fep/`](file:///home/pl/projects/ivory/docs/reference/macivory/fep/)
  - `Device-PROM` (85,602 bytes): FEP device driver overlay in 5-byte physical packing.
  - `IFEP-Kernel` (245,099 bytes): Full compiled Ivory FEP Kernel (`.flod` format).

---

## 5. Physical Disk Format Specifications (1280 Bytes/Sector)

Physical Ivory disk controllers (WD33C93 SCSI and Merlin ESDI) do **not** use the standard PC sector size of 512 bytes.

### 5.1 The 1280-Byte Sector Mathematics
In the Ivory architecture:
- 1 Lisp Machine page = **256 words**
- 1 Ivory word = **40 bits** (stored as **5 bytes** on physical media)
$$\text{Sector Size} = 256 \times 5 = 1280\text{ bytes}$$

Every sector on a Symbolics Ivory disk holds exactly one physical memory page.

### 5.2 Solid-State SCSI Emulation (BlueSCSI / ZuluSCSI / SCSI2SD)
Commodity USB-to-SATA/SCSI bridges and PC disk utilities cannot read or write 1280-byte sector disks without failing with `Invalid Block Size`. To run or image physical disks:
1. **BlueSCSI / ZuluSCSI Configuration**:
   The disk image must be configured in `bluescsi.ini` / `zuluscsi.ini`:
   ```ini
   [SCSI0]
   Vendor = "SYMBOLICS"
   Product = "SCSI-DISK"
   Version = "1.0"
   SectorSize = 1280
   ```
2. **Reading Images with `dd`**:
   Raw bitstream images created via `dd if=/dev/sgN of=disk.img bs=1280` produce exact 1:1 sector images suitable for emulation.

### 5.3 Symbolics FEP Disk Structure
An Ivory disk contains standard FEP partition structures:
- **`disk-label.fep`**: Stored at block 0. Describes drive cylinders, heads, sectors/track, and the partition map.
- **`fspt.fspt`**: File System Partition Table. Maps named partitions to block ranges:
  - `FEP0`: Contains FEP software (`>I330-kernel.fep`, `>I330-loaders.flod`, `boot.boot`).
  - `PAGE`: Dedicated linear paging space for virtual memory swap.
  - `LMFS`: Lisp Machine File System partition storing world files (`Genera-8-3.ilod`) and site configuration.
- **`free-pages.fep`**: Bitmap of unallocated disk pages.
- **`bad-blocks.fep`**: Defect reallocation table.

---

## 6. XL1200 Emulator Roadmap & Boot Paths

With these assets identified, `xl1200-emu` has three distinct paths to achieve a running Genera system:

```mermaid
flowchart TD
    subgraph "Path 1: Native Hardware Boot"
        A[FEP Boot ROM 115988/115989] -->|POST & Probe| B[WD33C93 SCSI Controller]
        B -->|1280 bytes/sector| C[Virtual Disk Image FEP0:]
        C -->|Load Kernel| D[IFEP-Kernel.flod]
        D -->|Load World| E[Genera-8-3.ilod in LMFS]
    end

    subgraph "Path 2: Coprocessor Life-Support"
        F[Host Life-Support Protocol] -->|Shared Memory 0o001011000| G[embCommunicationArea]
        G -->|Host Injects| H[MacIvory / UX IFEP-Kernel]
        H -->|Host Streams| I[Genera World Image]
    end

    subgraph "Path 3: Direct VLM World Load"
        J[Emulator Directly Maps] --> K[Genera-8-5.vlod]
        K -->|Bypasses PROM FEP| L[Genera Desktop]
    end
```

1. **Path 1 (Target of `xl1200-emu`)**: Emulate the WD33C93 SCSI controller and synthesize a minimal 1280-byte/sector disk image with a valid `disk-label.fep`, `fspt.fspt`, and the recovered `IFEP-Kernel`.
2. **Path 2 (Coprocessor Mode)**: Implement the host life-support queue protocol defined in `docs/reference/macivory/substrate/embed.c` to allow the Rust host binary to directly feed worlds into Ivory memory.
3. **Path 3 (VLM Compatibility)**: Implement a `.vlod` loader to boot Genera 8.5 directly into memory.
