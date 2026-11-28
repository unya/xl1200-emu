# Clean-Room XL1200 SCSI/CD-ROM Boot PROM & IFEP Overlay Deep-Dive Plan (`prom/`)

> **Status: Future / Proposed Design Plan (Tier 1.5, Priority #6)** — Not yet implemented. **Depends on:** [`docs/assembler-disassembler-plan.md`](assembler-disassembler-plan.md) (`tools/ivasm/`). Zero `libivory_core` ABI changes. See [`docs/ROADMAP.md`](ROADMAP.md) for overall sequencing.

**Target Artifact:** Clean-room Ivory Rev 4/4A Boot PROM (`prom/`) + IFEP internals guide & sample `.flod` overlay  
**Hardware & Format References:** [`docs/boot-rom.md`](boot-rom.md), [`docs/fep-rom-structure.md`](fep-rom-structure.md), [`docs/fep-architecture-and-boot-lifecycle.md`](fep-architecture-and-boot-lifecycle.md), [`docs/ifep-file-formats-and-decompilation.md`](ifep-file-formats-and-decompilation.md), [`docs/hardware-reference/04-merlin-ii-core-and-vmebus.md`](hardware-reference/04-merlin-ii-core-and-vmebus.md), [`docs/hardware-reference/05-xl1200-workstation-peripherals.md`](hardware-reference/05-xl1200-workstation-peripherals.md)

---

## 1. Executive Summary & Clean-Room Boundary

Booting `ivory-xl1200` today requires user-supplied Symbolics Boot PROM dumps (`115988`+`115989` or `rom.dump`, `IFEP promJ`). Once [`tools/ivasm/`](assembler-disassembler-plan.md) can assemble canonical Ivory Lisp S-expression sources directly into checksummed `IFEP prom` containers, this plan delivers two sequential milestones:

1. **Phase 1 — Clean-Room Open-Source XL1200 Boot PROM (`prom/`)**:
   - **SCSI-only** (WD33C93A controller). No ESDI or streaming tape; Ethernet netboot is permanently out of scope (Symbolics netboot relies on a local disk-resident FEP/boot world that loads the rest over the network rather than PROM-level network boot).
   - Boots `IFEP` kernels (e.g., `i328-kernel.fep`) from both **FEPFS SCSI hard disks (`FEP7:`, Target 0)** and **ISO-9660 SCSI CD-ROMs (`CART11:`, Target 4)** — allowing direct cold boot from a Genera 8.3 installation CD-ROM without proprietary Boot EPROM dumps.
   - Incorporates proven Merlin-II initialization lessons from the MiSTer FPGA stand-in PROM (`Symbolics-XL1200_MiSTer/tools/bootprom.py`), notably enabling the **Merlin-II main-board memory cache** (`PMA 0x0A000004`, mode 2) and populating the wired **Boot Comm Area** (`0xFFFE0000..0xFFFE003F`) before handing off to IFEP.
2. **Phase 2 — Deep IFEP Analysis, Custom `.flod` Overlays & New FEP Commands**:
   - Systematic disassembly and clean-room documentation of Symbolics IFEP (`i328-kernel.fep`, `i325-bol.fep`, and stock `.flod` overlays) using `ivasm disasm`.
   - Documenting the `0xF8001100` overlay window, Kernel Build UID matching, resident kernel service calling conventions, and command directory table, culminating in an open-source SDK macro kit and working custom `.flod` overlay that registers a new command at `FEP Command:`.

> [!IMPORTANT]
> **Compliance with Emulator Clean-Room & Anti-Cheating Rules**: `AGENTS.md` prohibits host-side synthetic bootloaders, fake string emitters, or guest-memory trampolines inside `emu/src/`. This Boot PROM is **100% genuine 40-bit Ivory guest firmware**, assembled into a standard checksummed `IFEP prom` container (`custom-rom.dump` + split `115988`/`115989` pair) and executed unmodified through `emu/src/loader.c`, cold Merlin-II reset, and real WD33C93A SCSI DMA registers. Authentic Symbolics `IFEP promJ` regression tests remain independent and untouched.

---

## 2. Phase 1: Minimal Clean-Room SCSI & CD-ROM Boot PROM

### 2.1 Boot Architecture & Flow

```mermaid
flowchart TD
    RESET["Ivory Cold Reset<br/>PC = 0xF8007162 (IFEP prom entry)"]
    POST["1. Minimal Merlin-II Bring-Up<br/>LEDs (0x0A000000), Cache Mode 2 (0x0A000004),<br/>PIT/Timers, Zone 31 RAM Size &amp; Boot Comm Area"]
    SCSI["2. WD33C93A SCSI Reset &amp; Bus Init<br/>0x44015000 / 0x44017800 / 0x4401A000..B800<br/>32 KiB SRAM DMA Ring (0x40005000)"]
    SEL{"3. Boot Device Probe<br/>(FEP7: Target 0 first,<br/>fallback/override CART11: Target 4)"}
    DISK["4A. SCSI Disk (FEP7:, Target 0)<br/>Read 1,280B Sector 0 (LABL magic)<br/>Extract fep_dpn (word 53) &amp; geometry"]
    CDROM["4B. SCSI CD-ROM (CART11:, Target 4)<br/>2,048B ISO-9660 PVD (LBA 16) + Dir Walk<br/>Locate i328-kernel.fep / IFEP-Kernel"]
    LOAD["5. Kernel Unpack &amp; Handoff<br/>Unpack 20-byte chunks (4x 40-bit words)<br/>into Zone 31 RAM, set Boot Comm Area unit,<br/>jump to IFEP Kernel entry"]

    RESET --> POST --> SCSI --> SEL
    SEL -- "Valid LABL + fep_dpn" --> DISK --> LOAD
    SEL -- "No bootable disk or CD override" --> CDROM --> LOAD
```

### 2.2 Hardware Initialization Requirements

1. **Merlin-II Main-Board Cache Mode 2 (`PMA 0x0A000004`)**:
   - Lesson confirmed by `Symbolics-XL1200_MiSTer/tools/bootprom.py`: IFEP itself does not enable the Merlin-II main-board memory cache; if the Boot PROM leaves it disabled, Genera boots with a hardware warning complaining that the cache is disabled/defective. Early PROM init must program mode 2 into `0x0A000004`.
2. **Merlin-II Board Control & Diagnostics**:
   - Drive the 8-bit Merlin-II status LEDs (`0x0A000000`) with documented milestone codes at each bring-up stage (POST, cache init, SCSI reset, target probe, kernel read, handoff, error halt).
   - Initialize the Z8530 Serial Ch.A (or minimal framebuffer text output) for concise single-line boot status and error diagnostics (`PROM: probing FEP7...`, `PROM: loading CART11:i328-kernel.fep...`).
3. **Wired Boot Comm Area (`0xFFFE0000..0xFFFE003F`)**:
   - Initialize `*BOOT-SPY-PC*` (`0xFFFE0004` → `0xFFFE0010`), memory size / physical configuration words, console configuration, and the active boot SCSI unit ID (`7 + target_id`: `7` for `FEP7:` Target 0, `11` for `CART11:` Target 4) so `i328-kernel.fep` inherits an authentic machine state indistinguishable from stock `IFEP promJ`.
4. **WD33C93A SCSI-Only Driver**:
   - Direct register access via Merlin-II I/O window (`0x44015000` AUX/ADDR/DATA, `0x44017800`/`0x44017900` DMA control/status, `0x4401A000..0x4401B800` DMA address/count).
   - Uses the 32 KiB SCSI SRAM DMA ring (`0x40005000`) and handles multi-chunk transfers exceeding 32 KiB (Phase `0x45` continuation), required when reading multi-hundred-KiB IFEP kernels from either disk or CD-ROM.
   - Implements the minimal SCSI command set: `TEST UNIT READY` (`0x00`), `REQUEST SENSE` (`0x03`), `INQUIRY` (`0x12`), `READ CAPACITY` (`0x25`), and `READ(10)` (`0x28`).

### 2.3 Boot Path A: FEPFS SCSI Hard Disk (`FEP7:`, Target 0)

- Issue `INQUIRY` + `READ(10)` for sector 0 (`1,280 B` logical block, or `5 × 256 B` / `2.5 × 512 B` per drive block size reported by `READ CAPACITY`).
- Validate the `LABL` disk label magic and extract geometry and boot pointers (documented in [`docs/fep-architecture-and-boot-lifecycle.md`](fep-architecture-and-boot-lifecycle.md)):
  - `ncylinders` (word 5), `nheads` (word 6), `npages_per_track` (word 7), `root_directory_dpn` (word 48), and **`fep_dpn` (word 53)**.
- Read the contiguous/extent-mapped IFEP kernel starting at `fep_dpn`, unpack each 1,280-byte page (64 × 20-byte chunks → 256 × 40-bit Ivory words) into its target Zone 31 RAM load VMA, verify the kernel header/checksum, write `FEP7:` boot unit metadata into the Boot Comm Area, and jump to the kernel entry point.

### 2.4 Boot Path B: ISO-9660 SCSI CD-ROM (`CART11:`, Target 4)

- Probe SCSI Target 4 (`INQUIRY` peripheral type `0x05` CD-ROM, `TEST UNIT READY`, `READ CAPACITY` confirming 2,048-byte logical sectors).
- **Minimal Read-Only ISO-9660 Parser**:
  - Read Primary Volume Descriptor at LBA 16 (verify `\x01CD001\x01`).
  - Extract the Root Directory Record (offset 156 in PVD) and walk directory entries (supporting case-insensitive comparison and stripping optional ISO-9660 `;1` version suffixes) to locate the IFEP kernel file on the Genera 8.3 distribution CD-ROM (e.g., `I328-KERNEL.FEP` / `IFEP-KERNEL` in root or standard boot directory).
  - Stream the file's extent using `READ(10)` in 2,048-byte sectors through a small reblocking buffer into 1,280-byte FEP pages (handling 20-byte chunks that straddle 2,048-byte CD-ROM sector boundaries cleanly!).
- Populate Boot Comm Area boot-device fields for `CART11:` (unit `11 = 7 + 4`) so IFEP mounts the CD-ROM automatically and permits running `Load World`, `Copy`, or the Genera 8.3 installer directly from CD-ROM without an existing FEPFS disk.

### 2.5 Boot Device Selection & Fallback

1. Default order: probe `FEP7:` (Target 0). If a valid `LABL` with a non-zero `fep_dpn` is present, boot from `FEP7:`.
2. Otherwise (blank disk, fresh install, or missing Target 0), probe `CART11:` (Target 4) and boot the IFEP kernel from ISO-9660 CD-ROM.
3. Optional interactive override: a short polling window (e.g., pressing `C` for CD-ROM or `D` for Disk on Serial Ch.A / keyboard, or checking an NVRAM boot-device flag) lets a user force CD-ROM boot even when a bootable hard disk is attached.

### 2.6 Planned Directory Layout (`prom/`)

```text
prom/
├── Makefile                    # Invokes tools/ivasm to build custom-rom.dump + 115988/115989
├── src/
│   ├── hw-defs.lisp            # Merlin-II PMA map, WD33C93A regs, Boot Comm Area offsets
│   ├── entry.lisp              # Reset vector (0xF8007162), LEDs, cache mode 2, RAM probe
│   ├── console.lisp            # Minimal Serial Ch.A / framebuffer status logging
│   ├── scsi-wd33c93a.lisp      # WD33C93A register + 32 KiB SRAM DMA ring driver
│   ├── fepfs-boot.lisp         # LABL parser, fep_dpn reader, 20-byte chunk unpacker
│   ├── iso9660-boot.lisp       # ISO-9660 PVD/directory walker + 2048B->1280B reblocker
│   └── boot-main.lisp          # Device selection, fallback, Boot Comm Area handoff
└── overlays/                   # (Phase 2) IFEP SDK & sample custom .flod overlays
    ├── ifep328-sdk.lisp        # Kernel UID, resident service entry macros, command table macros
    └── hello-overlay.lisp      # Sample clean-room .flod overlay adding a new FEP command
```

---

## 3. Phase 2: Deep Analysis of IFEP, Custom `.flod` Overlays & New Commands

Once `ivasm disasm` supports `:ifep-fep` and `:ifep-flod` containers, Phase 2 performs a structured clean-room analysis of Symbolics IFEP (`i328-kernel.fep`, `i325-bol.fep`, and stock `.flod` overlays on local user-supplied media) and documents the findings in a new reference manual (`docs/fep-internals-and-overlays.md`).

### 3.1 IFEP Internals Research Objectives

1. **Resident Kernel Memory Map (`i328-kernel.fep` & `i325-bol.fep`)**:
   - Map code sections, resident data/state globals, stack/scratch buffers, and the shared overlay window starting at `0xF8001100`.
   - Identify how `i325-bol.fep` (Boot Overlay Loader) bootstraps the command interpreter and mounts `FEP7:` / `CART11:`.
2. **Resident Kernel Service ABI & Calling Conventions**:
   - Catalog stable kernel entry points callable from overlays:
     - Console output (`write-string`, `format`, `terpri`, `write-hex`) and line/key input.
     - FEPFS file open/read/write/directory enumeration and raw SCSI block I/O.
     - Command-line parser & typed argument readers (pathname, number, keyword, switch parsing).
     - Abort / error signaling and clean return to `FEP Command:`.
3. **`.flod` Overlay Loader & Kernel UID Mechanics**:
   - Verify exact binary layout of `"IFEP overlayH"`, the 64-bit Kernel Build UID (`5c3931aef3e75a93` for IFEP 328), section headers, relocation/fixup records (if any), and checksum algorithm.
   - Determine how IFEP resolves an unknown command name by scanning `.flod` files in the FEPFS root directory (or explicit `Load Overlay`), checking their embedded command directory tables, and swapping the matching overlay into `0xF8001100`.
4. **Command Directory Table & Registration**:
   - Document the exact record layout of every command descriptor inside a `.flod` overlay (command name string, abbreviation/prefix matching rules, help string, argument descriptor, and entry VMA).
   - Investigate whether additional commands can also be registered dynamically in memory or solely through `.flod` directory entries.

### 3.2 Deliverable: Clean-Room `.flod` Overlay SDK & Demo Command

- Author `prom/overlays/ifep328-sdk.lisp` using `ivasm` assembly macros:
  - `(define-fep-overlay :name "CUSTOM" :kernel-uid #x5c3931aef3e75a93 ...)`
  - `(define-fep-command "Show Emulator Info" (:args ...) ...)`
- Assemble a sample overlay (`custom-diag.flod`), inject it into a test FEPFS disk image (using `ivory-fep-convert` offline file injection from [`docs/ROADMAP.md`](ROADMAP.md) Section 4), and execute the newly registered command live at `FEP Command:` inside `ivory-xl1200`.

---

## 4. Verification & Acceptance Criteria

| Gate | Command / Scenario | Pass Criteria |
| :--- | :--- | :--- |
| **Gate 1A — PROM Container Validity** | `make -C prom all` | Produces checksum-valid `custom-rom.dump` and split 64 KiB `115988`/`115989` pair accepted by `emu/src/loader.c` with zero warnings. |
| **Gate 1B — SCSI Hard Disk Boot (`FEP7:`)** | `ivory-xl1200 --rom prom/custom-rom.dump --disk <genera-fepfs.dsk>` | Boots cleanly through WD33C93A SCSI into `FEP Command:`, boots Genera 8.3 world, and reports **zero** Merlin-II memory-cache-disabled warnings. |
| **Gate 1C — ISO-9660 CD-ROM Boot (`CART11:`)** | `ivory-xl1200 --rom prom/custom-rom.dump --cdrom <genera-8.3.iso>` (blank/unformatted disk) | Probes Target 4, parses ISO-9660 PVD/directory, unpacks `i328-kernel.fep` across 2,048B → 1,280B boundaries, and reaches `FEP Command:` with `CART11:` recognized. |
| **Gate 2A — IFEP Internals Doc** | Review of `docs/fep-internals-and-overlays.md` | Complete clean-room reference of IFEP 328 overlay loader, Kernel UID check, command directory table, and resident service vectors (zero Symbolics binaries committed). |
| **Gate 2B — Live Custom `.flod` Command** | Inject `custom-diag.flod` into test FEPFS disk, invoke new command at `FEP Command:` via `scripts/xl1200-ctl.sh` | IFEP loads the overlay into `0xF8001100`, executes the custom command, prints expected output, and returns cleanly to `FEP Command:`. |
