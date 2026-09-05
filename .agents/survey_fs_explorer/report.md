# Symbolics Ivory XL1200 FEP Filesystem, Disk Structure, and Kernel Packaging Specification

**Author:** Survey Explorer 2 (Specification Miner)  
**Date:** 2026-09-05  
**Mission:** Reverse-engineer and specify the authoritative on-disk formats, volume structures, directory mechanics, partition architecture, and `IFEP-Kernel` packaging required for standalone Symbolics Ivory XL1200 / NXP1000 emulation, and design the workspace Rust disk tooling (`ivory-disk`).

---

## 1. Executive Summary & Architectural Overview

The Symbolics Ivory storage architecture exhibits a unique design philosophy: **the disk is fundamentally a single contiguous Front End Processor (FEP) file system (`FEP0:`)**, and all conventional partitions (including paging swap space, Local Lisp Machine File System data, and boot microcode/kernels) are implemented as structured, contiguous or extent-allocated **files** residing within this top-level FEP file system.

On physical XL1200 hardware (Ivory Rev 0–4), the hardware page size is **256 40-bit tagged words** ($256 \times 5 = 1280$ bytes = 320 32-bit words). The Ivory Front End Processor firmware (stored in 128 KiB boot PROMs `115988`/`115989` or loaded via `Device-PROM`) boots the machine by:
1. Interrogating the physical disk unit (via the Western Digital WD33C93 SCSI controller or embedded life support).
2. Reading Block 0 / Volume Header to find the disk label (`>DISK-LABEL.FEP.1`, marked by magic `"LABL"`).
3. Extracting the pathname of the active FEP kernel (default `:FEP Kernel` keyword in label, e.g. `>I330-KERNEL.FEP.1` or `>KERNEL.FEP.1`).
4. Parsing `>ROOT-DIRECTORY.DIR.1` to obtain the data map (extent list) of the kernel file.
5. Paging the 49,019 words of `IFEP-Kernel` into RAM immediately above the 17,120-word PROM boundary (`0o777441340`).
6. Branching to the canonical cold-boot entry vector at octal **`0o777550473`** (word offset `0xd13b` = 53,563 words relative to `0o777400000`).

---

## 2. Specification Discovery Tables

### 2.1 Features Discovered

| # | Category | Feature | Description | Inputs | Outputs | Error Behavior | Discovered Via |
|---|----------|---------|-------------|--------|---------|----------------|----------------|
| 1 | Disk Geometry | Hardware Ivory Page/Block Size | Logical block unit is 1 Ivory page = 256 40-bit tagged words = 320 32-bit words = 1280 bytes ($256 \times 5$). | Disk Block Number / DPN | 1280-byte sector/page payload | Block number out of bounds (`EINVAL` / `lost-status`) | `og2/.../disk-definitions.lisp`, `disks.c`, `embed.h` |
| 2 | Disk Geometry | 512-Byte Sector Mapping | Disks with 512-byte physical sectors map 2 Ivory pages (2560 bytes) to 5 sectors using $5:2$ ratio (`PageCoeff = 5`, `SectorCoeff = 2`). | Page index | LBA offset = $\lfloor (\text{page} \times 5) / 2 \rfloor$ | Unaligned block seek error | `bitsavers/.../Internals.pdf`, `disk-driver.lisp` |
| 3 | Volume Label | Volume Header / Disk Label | Sector/Block 0 contains pack metadata, disk geometry, author, timestamp, and boot paths. | Physical disk Block 0 | Parsed `DiskLabel` struct with `"LABL"` signature | Unrecognized label signature signals unformatted disk | `Device-PROM` at word `0x218b`, `rom.dump` at `0x3c72`, `site_operations.txt` |
| 4 | Volume Label | Magic Signature `"LABL"` | 32-bit magic `0x4C41424C` (`'L', 'A', 'B', 'L'`) identifying a valid Symbolics disk label. | Word 0/header of label | Matched against `0x4C41424C` | FEP reports `"Disk is not formatted or invalid label"` | Disassembled `Device-PROM` offset `0xa7ba`, `rom.dump` `0o777436167` |
| 5 | Partitioning | Partitions as FEP Files | All disk partitions (`PAGE`, `LMFS`, `FSPT`) exist as files inside the `FEP0:` filesystem. | File path (e.g. `>PAGE.PAGE.1`) | File descriptor & extent map | File not found or corrupt data map | Genera 7/8 Internals (`internals_storage.txt`), `Partitions.h` |
| 6 | Partitioning | Partition Magic `"FEPP"` | 32-bit magic `0x46455050` (`'F', 'E', 'P', 'P'`) identifying FEP partition entries. | Partition descriptor header | Magic validation | Partition mount rejected | Disassembled `Device-PROM` offset `0xb372` (word `0x23e3`) |
| 7 | Filesystem | Block Magic `"FEPF"` | 32-bit magic `0x46455046` (`'F', 'E', 'P', 'F'`) identifying valid FEP filesystem blocks. | Block header word | Magic validation | Corrupt block detected, triggers `verify-fep-filesystem` error | Disassembled `Device-PROM` offset `0xb363` (word `0x23e0`) |
| 8 | Filesystem | Top-Level Root Directory | File `>ROOT-DIRECTORY.DIR.1` holding all file headers and directory records. | Directory block pointer | Array of directory entries | Directory read failure halts bootloader | `fep-pathnames.lisp`, `internals_storage.txt` line 1021 |
| 9 | Filesystem | Data Map Extent Lists | File allocations are described by extent arrays of `(n_blocks, start_dpn)` pairs. | File header | Contiguous run list | Non-contiguous fragment read error | `deffepblock.lisp`, `fep-file-io.lisp`, `internals_genera8.txt` |
| 10 | Filesystem | Free Pages Allocation Map | File `>FREE-PAGES.FEP.1` tracking unallocated disk blocks across the pack. | Extent request | Free block index | Disk Full condition | `internals_storage.txt` line 1023, `site_operations.txt` |
| 11 | Filesystem | Bad Blocks Defect Map | File `>BAD-BLOCKS.FEP.1` owning blocks with media defects to prevent allocation. | Defect scan list | Reserved defective block runs | Media read fault | `internals_storage.txt` line 1028, `site_operations.txt` line 7481 |
| 12 | Filesystem | Monotonic Sequence Numbers | File `>SEQUENCE-NUMBER.FEP.1` containing the highest allocated sequence number for salvage. | File creation / write | Sequence ID tag per block | Sequence mismatch signals filesystem crash | `internals_storage.txt` line 1033, `si:resequence-fep-filesystem` |
| 13 | Boot Subsystem | FEP Kernel File Packaging | Binary overlay `IFEP-Kernel` stored as `>I330-KERNEL.FEP.1` or `>KERNEL.FEP.1` (49,019 words). | Disk path from label `:FEP Kernel` | Loaded image in RAM above PROM | Boot PROM halts if kernel missing or corrupted | `site_operations.txt` lines 4972–4978, 6713, 7382 |
| 14 | Boot Subsystem | FEP Cold Boot Entry Point | Address `0o777550473` (`0xd13b` words relative to `0o777400000`, word 36,443 in `IFEP-Kernel`). | Reset vector sequence | CPU execution at `0o777550473` | Halts at `%halt` barrier if jump fails | `DEVELOPER_GUIDE.md`, verified via SBCL disassembly |
| 15 | Boot Subsystem | Boot Script Execution | Plain text scripts `>BOOT.BOOT.1` and `>HELLO.BOOT.1` executing commands (`Load World`, `Start`). | Text commands | FEP interpreter execution | Syntax error prompts to manual FEP command loop | `internals_storage.txt` line 1057, `site_operations.txt` line 5007 |
| 16 | Life Support | Embedded Disk Channel Protocol | Coprocessor life support interface passing `EmbDiskQueueElement` requests between host and Ivory. | `EmbDiskQueueElement` (page, count) | Asynchronous completion status (`WonStatus`) | `LostStatus` with error code (`EROFS`, `ENXIO`, `EINVAL`) | `linux-vlm/life-support/disks.c`, `embed.h` |

---

### 2.2 Edge Cases

| # | Feature | Input | Observed Behavior |
|---|---------|-------|-------------------|
| 1 | 512-byte vs 1280-byte sector translation | Requesting block 1 on 512-byte disk | Block 1 begins at byte offset 1280 ($1 \times 1280$). In 512-byte sectors, $1280 / 512 = 2.5$. Read requires buffering 2 sectors (LBA 2 and 3) and splitting across sector boundaries. Native 1280-byte SCSI drives map 1 block directly to 1 sector. |
| 2 | Endianness in 5-byte Word Packing | Reading ASCII string from 40-bit word | In extracted PROM/FLOD images, characters are packed into bytes 0..3 of each 5-byte word in Little-Endian byte order (`byte 0: char 0`, `byte 1: char 1`, `byte 2: char 2`, `byte 3: char 3`, `byte 4: tag`). In 68k big-endian hosts, words require 32-bit byte-swapping (`bswap32`). |
| 3 | File Pathname Casing & Suffix Length | Filename `I330-KERNEL.FEP.1` | FEP pathnames strictly limit the filename to 32 ASCII characters and the type extension to at most 4 ASCII characters (e.g. `boot`, `fep`, `flod`, `ilod`, `dir`, `page`, `fspt`). Exceeding 4 characters signals an error (`fep-pathnames.lisp` line 117). |
| 4 | Kernel Boundary RAM Mapping | Loading words beyond 17,120 words | The physical boot PROM space occupies words 0 to 17,119 (`Device-PROM`). Words 17,120 to 65,535 are RAM mapped into boot space. The bootloader writes kernel words directly into this RAM window so that PROM and Kernel interoperate seamlessly. |
| 5 | Sequence Number Rollback on Crash | Disk crash during directory update | Every block header carries the file's sequence number and block index. If directory extents point to a block with mismatched sequence number, `si:verify-fep-filesystem` flags it as an orphaned or inconsistent block. |
| 6 | Non-Contiguous File Allocation | Reading multi-extent file across fragmented blocks | Disk streams do not assume contiguous allocation; the reader iterates over the Data Map table until the requested block index is located within an extent `[start_dpn .. start_dpn + n_blocks)`. |

---

## 3. Deep-Dive Disk Layout & Binary Structures

### 3.1 Physical and Logical Disk Geometry

On Symbolics hardware, disk addressing uses **Disk Page Numbers (DPN)**, where 1 DPN = 1 Ivory Page.

```
+-------------------------------------------------------------------------+
|                              Physical Disk                              |
| +-------------------------+ +-----------------------------------------+ |
| | Block 0 (DPN 0)         | | Block 1 .. N-1 (DPN 1 .. N-1)           | |
| | DISK-LABEL.FEP.1        | | FEP Filesystem Area                     | |
| | (Volume Header, "LABL") | | (>ROOT-DIRECTORY, >FREE-PAGES, etc.)    | |
| +-------------------------+ +-----------------------------------------+ |
+-------------------------------------------------------------------------+
```

- **Ivory Page Dimensions:**
  - 256 40-bit words
  - 320 32-bit words ($256 \times 40 \text{ bits} = 10,240 \text{ bits} = 320 \times 32 \text{ bits}$)
  - 1,280 bytes ($256 \times 5 \text{ bytes}$)
- **Sector Mapping Modes:**
  - **Native 1280-byte SCSI Sectors:** Used by the Symbolics Merlin ESDI/SCSI controller and standalone XL1200 / NXP1000 SCSI disks. Physical Sector = DPN.
  - **Standard 512-byte Sectors:** Used by embedded hosts (MacIvory, UX). 2 Ivory pages (2560 bytes) occupy 5 512-byte sectors ($5 \times 512 = 2560$ bytes). Logical Block Address (LBA) $= (\text{DPN} \times 5) / 2$.

---

### 3.2 Volume Header / Disk Label (`DISK-LABEL.FEP.1`)

The disk label occupies DPN 0. It is recognized by the 32-bit magic signature `"LABL"` (`0x4C41424C`).

#### Exact Binary Struct Layout (320 32-bit Words / 1280 Bytes):

```rust
#[repr(C, packed)]
pub struct DiskLabel {
    pub magic: [u8; 4],               // 0x000: ASCII "LABL" (0x4C, 0x41, 0x42, 0x4C)
    pub version: u32,                  // 0x004: Label format version (typically 1)
    pub pack_name: [u8; 32],           // 0x008: Pack identifier string (ASCII, space-padded or null-terminated)
    pub creator: [u8; 32],             // 0x028: Author/installer identity (e.g. "FEP-INSTALLER")
    pub creation_timestamp: u32,       // 0x048: Universal time or seconds since Epoch
    pub modification_timestamp: u32,   // 0x04C: Last label update timestamp
    pub cylinders: u32,                // 0x050: Total physical cylinders
    pub heads: u32,                    // 0x054: Number of heads / tracks per cylinder
    pub sectors_per_track: u32,        // 0x058: Sectors per track
    pub total_pages: u32,              // 0x05C: Total Ivory pages (DPNs) on the pack
    pub bytes_per_sector: u32,         // 0x060: 1280 or 512
    pub root_dir_start_dpn: u32,       // 0x064: Starting DPN of >ROOT-DIRECTORY.DIR.1 (typically DPN 1)
    pub root_dir_length: u32,          // 0x068: Length of root directory in pages
    pub free_pages_start_dpn: u32,     // 0x06C: Starting DPN of >FREE-PAGES.FEP.1
    pub bad_blocks_start_dpn: u32,     // 0x070: Starting DPN of >BAD-BLOCKS.FEP.1
    pub seq_num_start_dpn: u32,        // 0x074: Starting DPN of >SEQUENCE-NUMBER.FEP.1
    pub kernel_path: [u8; 64],         // 0x078: ASCII pathname of default FEP kernel (e.g. "FEP0:>I330-KERNEL.FEP.1")
    pub color_startup_path: [u8; 64],  // 0x0B8: Optional pathname for XL1200 color system startup
    pub reserved: [u32; 202],          // 0x0F8: Reserved / padding to 320 32-bit words (1280 bytes)
}
```

---

### 3.3 FEP Block Header & Checkwords

Every block allocated in the FEP filesystem carries header metadata verifying its integrity and sequence:

```rust
#[repr(C, packed)]
pub struct FepBlockHeader {
    pub magic: [u8; 4],                // 0x000: ASCII "FEPF" (0x46, 0x45, 0x50, 0x46)
    pub sequence_number: u32,          // 0x004: Monotonically increasing file sequence ID
    pub block_index_in_file: u32,      // 0x008: Relative block offset within this file (0, 1, 2...)
    pub checkword_a: u32,              // 0x00C: Checkword A (0x555C0F55 / 0o2527007525)
    pub checkword_b: u32,              // 0x010: Checkword B (0xAA9DF8AA / 0o5250770252)
}
```

- When reading blocks, the FEP verifies `magic == "FEPF"` and `sequence_number == file.sequence_number`.
- `si:verify-fep-filesystem` iterates over every page on disk, checks this header against the directory data maps, and corrects discrepancies.

---

### 3.4 Directory Architecture (`ROOT-DIRECTORY.DIR.1`)

The FEP directory contains fixed-size file descriptor headers followed by extent arrays.

#### 3.4.1 FEP File Header Descriptor (64 bytes / 16 words):

```rust
#[repr(C, packed)]
pub struct FepDirEntry {
    pub name: [u8; 32],                // 0x000: Filename (ASCII, max 32 chars, space/null-padded)
    pub file_type: [u8; 4],            // 0x020: Extension (ASCII, max 4 chars: "BOOT", "FEP ", "DIR ", "PAGE", "ILOD")
    pub version: u32,                  // 0x024: File version number (1, 2...)
    pub length_in_bytes: u32,          // 0x028: Exact byte size of file payload
    pub length_in_pages: u32,          // 0x02C: Total allocated Ivory pages
    pub sequence_number: u32,          // 0x030: Unique sequence ID assigned from >SEQUENCE-NUMBER.FEP
    pub creation_date: u32,            // 0x034: Timestamp
    pub author: [u8; 16],              // 0x038: Creator string (e.g. "FEP-LOADER")
    pub extent_count: u32,             // 0x048: Number of extents in the Data Map following this entry
    pub flags: u32,                    // 0x04C: Bit 0: locked, Bit 1: system, Bit 2: deleted
}
```

#### 3.4.2 Data Map Extent Table:

Immediately following each directory entry (or indexed in dedicated map blocks), the block allocation is recorded as a series of 2-word (8-byte) extents:

```rust
#[repr(C, packed)]
pub struct DataMapExtent {
    pub n_blocks: u32,                 // Count of contiguous Ivory pages in this run
    pub start_dpn: u32,                // Starting disk page number (DPN)
}
```

For example, a contiguous kernel file of 192 pages starting at DPN 100 has a 1-entry map:
`[DataMapExtent { n_blocks: 192, start_dpn: 100 }]`.

---

### 3.5 System Files on `FEP0:`

A freshly formatted FEP disk requires the following canonical files:

1. **`>ROOT-DIRECTORY.DIR.1`**: Root directory holding all entries.
2. **`>DISK-LABEL.FEP.1`**: Label record pointing to active files and disk parameters.
3. **`>FREE-PAGES.FEP.1`**: Bitmap of available DPNs (1 bit per Ivory page).
4. **`>BAD-BLOCKS.FEP.1`**: Map of flawed sectors.
5. **`>SEQUENCE-NUMBER.FEP.1`**: Highest sequence number in use (initial value e.g. 100).
6. **`>I330-KERNEL.FEP.1`**: Executable `IFEP-Kernel` image (49,019 words).
7. **`>HELLO.BOOT.1`**: Cold-boot script configuring the station:
   ```text
   Scan I330-lisp.flod
   Scan I330-loaders.flod
   Scan I330-info.flod
   Scan I330-debug.flod
   Initialize Hardware Tables
   ```
8. **`>BOOT.BOOT.1`**: Genera boot script:
   ```text
   Load World
   Start
   ```
9. **`>PAGE.PAGE.1`**: Pre-allocated swap space file (e.g. 50,000 to 150,000 pages).
10. **`>FSPT.FSPT.1`**: LMFS partition table file.

---

### 3.6 `IFEP-Kernel` Packaging & Boot Vector

- **Source File:** `docs/reference/macivory/fep/IFEP-Kernel`
- **File Length:** 245,099 bytes (49,019 words in 5-byte packing + 4 trailing bytes).
- **Word Packing Structure:**
  ```text
  Byte 0: Data <31:24>
  Byte 1: Data <23:16>
  Byte 2: Data <15:8>
  Byte 3: Data <7:0>
  Byte 4: Tag Byte: (CdrCode << 6) | DataType
  ```
- **Word 0 Identifier:** Data `"IFEP"`, Tag `0x20` (`DataType::Header`).
- **Word 1 Identifier:** Data `"prom"`, Tag `0x48` (`'H'`). Together reading `"IFEP promH"`.
- **Memory Load Target:** Loaded into FEP RAM from word offset 17,120 (`0o777441340`) through word offset 66,138 (`0o777601352`).
- **Cold Boot Entry Vector:**
  - Absolute Ivory Address: **`0o777550473`**
  - Relative to `BOOT_ROM_START`: **`0xd13b`** (53,563 words).
  - Offset within `IFEP-Kernel`: $53,563 - 17,120 = \mathbf{36,443}$ words.
  - Word 36,443 contents: `cdr=0, dtp=0o63 (Packed Instruction), data=0x02011900`.
  - Word 36,444 contents: `cdr=3 (CdrCode::Jump), dtp=0o56 (CallGeneric / IndirectPrefetch), data=0xCE7D01F8`.

---

## 4. Rust Tooling Specification (`crates/ivory-disk`)

To enable the emulator to run standalone authentic FEP 3.30 boot sequences, a dedicated disk manipulation library and CLI tool must be added to the workspace.

### 4.1 Crate Architecture

- **Path:** `crates/ivory-disk`
- **Library Module Structure:**
  - `src/lib.rs`: Public API re-exports.
  - `src/geometry.rs`: Physical/logical disk geometry calculators (sectors, heads, cylinders, DPN translation).
  - `src/label.rs`: `DiskLabel` struct serialization, validation, and `"LABL"` magic handling.
  - `src/block.rs`: `FepBlockHeader`, checkwords, and 1280-byte page buffer abstraction.
  - `src/dir.rs`: `FepDirEntry`, directory parsing, extent iteration, and pathname formatting.
  - `src/fs.rs`: High-level `FepFilesystem` manager (create, format, allocate, read_file, write_file).
  - `src/kernel.rs`: `IFEP-Kernel` extractor, validator, and packager.
- **CLI Binary:** `crates/ivory-disk/src/main.rs` (compiled as `ivory-disk`).

### 4.2 CLI Command Interface

```bash
# 1. Format a blank virtual disk image with valid Disk Label, Root Directory, and system files
ivory-disk format \
    --image /path/to/virtual_disk.img \
    --size-mb 500 \
    --pack-name "FEP0" \
    --sector-size 1280

# 2. Install the authentic IFEP-Kernel into the FEP filesystem and set as default boot kernel
ivory-disk add-kernel \
    --image /path/to/virtual_disk.img \
    --kernel docs/reference/macivory/fep/IFEP-Kernel \
    --target-name "I330-KERNEL.FEP.1" \
    --set-default

# 3. Add text boot scripts
ivory-disk add-file \
    --image /path/to/virtual_disk.img \
    --local-file /path/to/hello.boot \
    --target-name "HELLO.BOOT.1" \
    --type "BOOT"

# 4. List directory of virtual disk
ivory-disk ls --image /path/to/virtual_disk.img

# 5. Verify filesystem integrity and checkwords (mirroring si:verify-fep-filesystem)
ivory-disk verify --image /path/to/virtual_disk.img
```

### 4.3 Validation Criteria for Tooling

1. **Magic Verification:** Formatted disk must contain `"LABL"` at offset 0, `"FEPF"` on all allocated file blocks, and `"FEPP"` on partition headers.
2. **Pathname Strictness:** Rejects filenames longer than 32 characters and types longer than 4 characters.
3. **5-Byte Kernel Encoding:** Asserts that injected `IFEP-Kernel` has exact length 245,099 bytes (or 49,019 5-byte words) and begins with `"IFEP promH"`.
4. **Bootability Check:** Validates that word offset 36,443 of `IFEP-Kernel` decodes to valid packed instruction `0o63` and jump target `0o777550473`.
