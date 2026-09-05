# Milestone 1 Explorer 1 Report: Crate Architecture, Geometry, Disk Label & Block Headers

**Author:** Milestone 1 Explorer 1 (Architectural Planner)  
**Date:** 2026-09-05  
**Target Crate:** `crates/ivory-disk`  
**Dependencies:** `ivory-core`, `thiserror`, `byteorder`, `clap`, `tracing`, `anyhow`  

---

## 1. Executive Summary

This report delivers the complete architectural blueprint and production-ready Rust interface specifications for the foundational modules of `crates/ivory-disk`. 

On standalone Symbolics Ivory hardware (XL1200 / NXP1000 / Domino / Merlin), disk storage is organized around the **Front End Processor (FEP) filesystem (`FEP0:`)**. The fundamental physical and logical unit of allocation is the **Ivory Page / Disk Page Number (DPN)**:
$$\mathbf{1\text{ Ivory Page} = 256\text{ 40-bit tagged words} = 320\text{ 32-bit words} = 1,280\text{ bytes} = 10\text{ kilobits}}$$

The foundational layer planned here consists of three core modules:
1. **`src/geometry.rs`**: Mathematical conversion between DPNs, raw byte offsets, Logical Block Addresses (LBA for both native 1280-byte SCSI sectors and 512-byte host sectors), and physical Cylinder/Head/Sector (CHS) tuples, with preset geometries for standard pack capacities (500 MB, 1 GB, 2 GB).
2. **`src/label.rs`**: The Volume Header / Pack Label residing strictly at **DPN 0 (Sector 0)**, identified by magic signature **`"LABL"` (`0x4C41424C`)**, version 1, spanning exactly **320 32-bit words (1,280 bytes)**. This report resolves a critical sizing anomaly in previous survey drafts, proving that the struct consists of 248 defined bytes followed by **1,032 reserved bytes (258 `u32` words)** to achieve the bit-exact 1,280-byte sector footprint.
3. **`src/block.rs`**: The file block framing structure used across all allocated blocks on disk (DPN $1 \dots N-1$), defined by **`FepBlockHeader`** (20 bytes: magic **`"FEPF"` (`0x46455046`)**, monotonic sequence number, relative block index, and checkwords **`0x555C0F55`** and **`0xAA9DF8AA`**), wrapped in the **`FepBlock`** 1,280-byte buffer container (20-byte header + 1,260-byte payload).

All multi-byte numeric words are specified with **Big-Endian byte order**, matching Symbolics firmware conventions and the Western Digital WD33C93 SCSI controller DMA bus protocol.

---

## 2. Workspace Integration & Cargo Configuration

### 2.1 Workspace Root Integration (`/home/pl/projects/ivory/Cargo.toml`)

The root workspace manifest must be updated to include `"crates/ivory-disk"` under `members`:

```toml
[workspace]
resolver = "2"
members = [
    "crates/ivory-core",
    "crates/ivory-rom",
    "crates/ivory-disasm",
    "crates/xl1200-emu",
    "crates/ivory-tape",
    "crates/ivory-disk",
]
```

### 2.2 Crate Manifest (`crates/ivory-disk/Cargo.toml`)

The crate provides both a library (`ivory_disk`) consumed by `xl1200-emu` and integration tests, and a standalone CLI binary (`ivory-disk`):

```toml
[package]
name = "ivory-disk"
version.workspace = true
edition.workspace = true
license.workspace = true
description = "Disk formatting, FEP filesystem manipulation, and virtual disk image tooling for Symbolics Ivory"

[lib]
name = "ivory_disk"
path = "src/lib.rs"

[[bin]]
name = "ivory-disk"
path = "src/main.rs"

[dependencies]
ivory-core = { path = "../ivory-core" }
thiserror.workspace = true
byteorder.workspace = true
clap = { workspace = true, features = ["derive"] }
tracing.workspace = true
tracing-subscriber.workspace = true
anyhow.workspace = true
serde = { workspace = true, optional = true }

[features]
default = []
serde = ["dep:serde", "ivory-core/serde"]
```

### 2.3 Module Hierarchy (`crates/ivory-disk/src/lib.rs`)

```rust
//! `ivory-disk`: Symbolics Ivory virtual disk formatting and FEP filesystem library.

pub mod block;
pub mod dir;
pub mod error;
pub mod fs;
pub mod geometry;
pub mod kernel;
pub mod label;

pub use block::{FepBlock, FepBlockHeader};
pub use error::DiskError;
pub use geometry::DiskGeometry;
pub use label::DiskLabel;
```

---

## 3. Geometry Module Specification (`src/geometry.rs`)

### 3.1 Mathematical Principles & Invariants

1. **Hardware Ivory Page Size**:
   - 256 40-bit Ivory words.
   - Packed as $256 \times 5 = 1,280$ bytes.
   - Represented as 320 32-bit words ($320 \times 4 = 1,280$ bytes).
   - In kilobits: $1,280 \times 8 = 10,240\text{ bits} = 10\text{ kilobits}$ (confirming OpenGenera `pages kilobits` macro `#-(and IMach (not VLM)) (*10 pages)`).
2. **Disk Page Number (DPN)**:
   - DPN is the canonical 0-based page index across the disk pack.
   - $\text{Byte Offset} = \text{DPN} \times 1,280$.
   - $\text{DPN} = \text{Byte Offset} / 1,280$ (with strictly enforced assertion: $\text{Byte Offset} \pmod{1,280} == 0$).
3. **LBA Mapping Modes**:
   - **Native 1280-Byte SCSI Mode (`bytes_per_sector == 1280`)**:
     - Used by standalone XL1200 / NXP1000 SCSI disks (WD33C93) and Merlin ESDI disks.
     - 1 Physical Sector = 1 Ivory Page = 1 DPN.
     - $\text{LBA} = \text{DPN}$.
   - **Standard 512-Byte Sector Mode (`bytes_per_sector == 512`)**:
     - Used by embedded coprocessors (MacIvory / UX1200) mapping onto standard host partitions.
     - 2 Ivory pages ($2 \times 1,280 = 2,560\text{ bytes}$) occupy 5 512-byte sectors ($5 \times 512 = 2,560\text{ bytes}$).
     - Ratio: $\text{PageCoeff} = 5$, $\text{SectorCoeff} = 2$.
     - $\text{LBA} = (\text{DPN} \times 5) / 2$.
     - Every even DPN starts at a 512-byte boundary; odd DPNs start at offset 256 bytes into a 512-byte sector.
4. **Cylinder / Head / Sector (CHS) Conversion**:
   - $\text{Sectors Per Cylinder} = \text{heads} \times \text{sectors\_per\_track}$.
   - $\text{Total Pages} = \text{cylinders} \times \text{sectors\_per\_cylinder}$.
   - Forward conversion ($\text{DPN} \to \text{CHS}$):
     $$\text{cyl} = \lfloor \text{DPN} / \text{Sectors Per Cylinder} \rfloor$$
     $$\text{rem} = \text{DPN} \pmod{\text{Sectors Per Cylinder}}$$
     $$\text{head} = \lfloor \text{rem} / \text{sectors\_per\_track} \rfloor$$
     $$\text{sector} = \text{rem} \pmod{\text{sectors\_per\_track}}$$
   - Reverse conversion ($\text{CHS} \to \text{DPN}$):
     $$\text{DPN} = (\text{cyl} \times \text{heads} + \text{head}) \times \text{sectors\_per\_track} + \text{sector}$$
5. **Standard Presets (Clean Modulo 512 Sectors/Cylinder)**:
   - With standard SCSI geometry $\text{heads} = 16$, $\text{sectors\_per\_track} = 32$ ($\text{sectors\_per\_cylinder} = 512$):
     - **500 MB**: $524,288,000\text{ bytes} = 409,600\text{ pages} \implies 800\text{ cylinders}$ ($800 \times 16 \times 32 = 409,600$).
     - **1 GB**: $1,048,576,000\text{ bytes} = 819,200\text{ pages} \implies 1,600\text{ cylinders}$ ($1,600 \times 16 \times 32 = 819,200$).
     - **2 GB**: $2,097,152,000\text{ bytes} = 1,638,400\text{ pages} \implies 3,200\text{ cylinders}$ ($3,200 \times 16 \times 32 = 1,638,400$).

### 3.2 Exact Rust Implementation Design (`src/geometry.rs`)

```rust
//! Physical and logical disk geometry calculations for Symbolics Ivory disks.

use thiserror::Error;

/// Fundamental Ivory Page and Sector dimensions.
pub const IVORY_PAGE_WORDS_40: usize = 256;
pub const IVORY_PAGE_WORDS_32: usize = 320;
pub const SECTOR_SIZE_1280: u32 = 1280;
pub const SECTOR_SIZE_512: u32 = 512;
pub const SECTOR_SIZE_DEFAULT: u32 = SECTOR_SIZE_1280;
pub const BYTES_PER_IVORY_WORD: usize = 5;
pub const BITS_PER_IVORY_PAGE: usize = 10_240;

/// Errors arising from geometry translations and boundary checks.
#[derive(Error, Debug, Clone, PartialEq, Eq)]
pub enum GeometryError {
    #[error("DPN {dpn} exceeds disk capacity (total pages: {total_pages})")]
    DpnOutOfBounds { dpn: u32, total_pages: u32 },

    #[error("Byte offset {offset} is not aligned to Ivory page boundary (1280 bytes)")]
    UnalignedByteOffset { offset: u64 },

    #[error("Invalid sector size {0}: must be 1280 (native) or 512 (mapped)")]
    InvalidSectorSize(u32),

    #[error("CHS ({cyl}, {head}, {sector}) exceeds limits ({max_cyl}, {max_head}, {max_sec})")]
    ChsOutOfBounds {
        cyl: u32,
        head: u32,
        sector: u32,
        max_cyl: u32,
        max_head: u32,
        max_sec: u32,
    },

    #[error("Invalid disk dimensions: {0}")]
    InvalidDimensions(String),
}

/// Disk geometry definition holding physical and logical dimensions.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DiskGeometry {
    pub cylinders: u32,
    pub heads: u32,
    pub sectors_per_track: u32,
    pub bytes_per_sector: u32,
}

impl DiskGeometry {
    /// Construct a new DiskGeometry with validation.
    pub fn new(
        cylinders: u32,
        heads: u32,
        sectors_per_track: u32,
        bytes_per_sector: u32,
    ) -> Result<Self, GeometryError> {
        if cylinders == 0 || heads == 0 || sectors_per_track == 0 {
            return Err(GeometryError::InvalidDimensions(
                "Cylinders, heads, and sectors_per_track must be non-zero".to_string(),
            ));
        }
        if bytes_per_sector != SECTOR_SIZE_1280 && bytes_per_sector != SECTOR_SIZE_512 {
            return Err(GeometryError::InvalidSectorSize(bytes_per_sector));
        }
        Ok(Self {
            cylinders,
            heads,
            sectors_per_track,
            bytes_per_sector,
        })
    }

    /// Construct standard 500 MB pack geometry (800 cyl, 16 heads, 32 spt, 1280 bps = 409,600 pages).
    pub fn preset_500mb() -> Self {
        Self {
            cylinders: 800,
            heads: 16,
            sectors_per_track: 32,
            bytes_per_sector: SECTOR_SIZE_1280,
        }
    }

    /// Construct standard 1 GB pack geometry (1600 cyl, 16 heads, 32 spt, 1280 bps = 819,200 pages).
    pub fn preset_1gb() -> Self {
        Self {
            cylinders: 1600,
            heads: 16,
            sectors_per_track: 32,
            bytes_per_sector: SECTOR_SIZE_1280,
        }
    }

    /// Construct standard 2 GB pack geometry (3200 cyl, 16 heads, 32 spt, 1280 bps = 1,638,400 pages).
    pub fn preset_2gb() -> Self {
        Self {
            cylinders: 3200,
            heads: 16,
            sectors_per_track: 32,
            bytes_per_sector: SECTOR_SIZE_1280,
        }
    }

    /// Compute geometry for an arbitrary disk size in megabytes.
    pub fn from_size_mb(size_mb: u32, bytes_per_sector: u32) -> Result<Self, GeometryError> {
        if size_mb == 0 {
            return Err(GeometryError::InvalidDimensions("Disk size must be > 0 MB".to_string()));
        }
        if bytes_per_sector != SECTOR_SIZE_1280 && bytes_per_sector != SECTOR_SIZE_512 {
            return Err(GeometryError::InvalidSectorSize(bytes_per_sector));
        }

        let total_bytes = (size_mb as u64) * 1024 * 1024;
        let total_pages = (total_bytes / (SECTOR_SIZE_1280 as u64)) as u32;

        let heads = 16;
        let sectors_per_track = 32;
        let sectors_per_cyl = heads * sectors_per_track; // 512
        let cylinders = total_pages.div_ceil(sectors_per_cyl);

        Ok(Self {
            cylinders,
            heads,
            sectors_per_track,
            bytes_per_sector,
        })
    }

    /// Number of sectors per cylinder.
    #[inline]
    pub fn sectors_per_cylinder(&self) -> u32 {
        self.heads * self.sectors_per_track
    }

    /// Total Ivory pages (DPNs) represented by this geometry.
    #[inline]
    pub fn total_pages(&self) -> u32 {
        self.cylinders * self.sectors_per_cylinder()
    }

    /// Total storage size of the disk image in raw bytes.
    #[inline]
    pub fn total_bytes(&self) -> u64 {
        (self.total_pages() as u64) * (self.bytes_per_sector as u64)
    }

    /// Translate DPN into byte offset within the disk image.
    pub fn dpn_to_byte_offset(&self, dpn: u32) -> Result<u64, GeometryError> {
        let total = self.total_pages();
        if dpn >= total {
            return Err(GeometryError::DpnOutOfBounds {
                dpn,
                total_pages: total,
            });
        }
        // In both native (1280) and mapped (512) modes, logical Ivory pages span 1280 bytes.
        Ok((dpn as u64) * (SECTOR_SIZE_1280 as u64))
    }

    /// Translate raw byte offset back to DPN.
    pub fn byte_offset_to_dpn(&self, offset: u64) -> Result<u32, GeometryError> {
        if offset % (SECTOR_SIZE_1280 as u64) != 0 {
            return Err(GeometryError::UnalignedByteOffset { offset });
        }
        let dpn = (offset / (SECTOR_SIZE_1280 as u64)) as u32;
        let total = self.total_pages();
        if dpn >= total {
            return Err(GeometryError::DpnOutOfBounds {
                dpn,
                total_pages: total,
            });
        }
        Ok(dpn)
    }

    /// Translate DPN to physical controller LBA.
    pub fn dpn_to_lba(&self, dpn: u32) -> Result<u64, GeometryError> {
        let total = self.total_pages();
        if dpn >= total {
            return Err(GeometryError::DpnOutOfBounds {
                dpn,
                total_pages: total,
            });
        }
        if self.bytes_per_sector == SECTOR_SIZE_1280 {
            Ok(dpn as u64)
        } else {
            // 512-byte sectors: 2 pages = 5 sectors.
            Ok(((dpn as u64) * 5) / 2)
        }
    }

    /// Translate controller LBA to DPN.
    pub fn lba_to_dpn(&self, lba: u64) -> Result<u32, GeometryError> {
        if self.bytes_per_sector == SECTOR_SIZE_1280 {
            let dpn = lba as u32;
            let total = self.total_pages();
            if dpn >= total {
                return Err(GeometryError::DpnOutOfBounds {
                    dpn,
                    total_pages: total,
                });
            }
            Ok(dpn)
        } else {
            let dpn = ((lba * 2) / 5) as u32;
            let total = self.total_pages();
            if dpn >= total {
                return Err(GeometryError::DpnOutOfBounds {
                    dpn,
                    total_pages: total,
                });
            }
            Ok(dpn)
        }
    }

    /// Translate DPN into Cylinder, Head, Sector tuple.
    pub fn dpn_to_chs(&self, dpn: u32) -> Result<(u32, u32, u32), GeometryError> {
        let total = self.total_pages();
        if dpn >= total {
            return Err(GeometryError::DpnOutOfBounds {
                dpn,
                total_pages: total,
            });
        }
        let spc = self.sectors_per_cylinder();
        let cyl = dpn / spc;
        let rem = dpn % spc;
        let head = rem / self.sectors_per_track;
        let sec = rem % self.sectors_per_track;
        Ok((cyl, head, sec))
    }

    /// Translate Cylinder, Head, Sector tuple to DPN.
    pub fn chs_to_dpn(&self, cyl: u32, head: u32, sec: u32) -> Result<u32, GeometryError> {
        if cyl >= self.cylinders || head >= self.heads || sec >= self.sectors_per_track {
            return Err(GeometryError::ChsOutOfBounds {
                cyl,
                head,
                sector: sec,
                max_cyl: self.cylinders,
                max_head: self.heads,
                max_sec: self.sectors_per_track,
            });
        }
        let dpn = (cyl * self.heads + head) * self.sectors_per_track + sec;
        Ok(dpn)
    }

    /// Calculate total Ivory pages required to store N 40-bit words.
    #[inline]
    pub fn words_to_pages(words: usize) -> usize {
        words.div_ceil(IVORY_PAGE_WORDS_40)
    }

    /// Calculate total Ivory pages required to store N bytes.
    #[inline]
    pub fn bytes_to_pages(bytes: usize) -> usize {
        bytes.div_ceil(SECTOR_SIZE_1280 as usize)
    }
}
```

---

## 4. Disk Label Module Specification (`src/label.rs`)

### 4.1 Structural Analysis & Size Validation

The Disk Label occupies **DPN 0 (Sector 0)**. When the FEP bootloader initializes storage (via WD33C93 SCSI `READ(10)` of LBA 0), it verifies the label header to extract pack geometry and locate the default boot kernel.

#### Resolution of Struct Sizing Anomaly
Previous survey notes cited a struct definition containing `reserved: [u32; 202]`. Rigorous field-by-field byte calculation reveals:
- Defined header fields (offsets `0x000` to `0x0F8`): **248 bytes = 62 32-bit words**.
- Total sector footprint: **1,280 bytes = 320 32-bit words**.
- True reserved padding requirement:
  $$1,280 - 248 = 1,032\text{ bytes} = \mathbf{258\text{ \texttt{u32} words}} \quad (258 \times 4 = 1,032\text{ bytes})$$
Setting `reserved: [u32; 258]` guarantees that `std::mem::size_of::<DiskLabel>() == 1280` exactly.

#### Field Inventory
| Offset (Hex) | Offset (Dec) | Field | Type | Size | Description |
|---|---|---|---|---|---|
| `0x000` | 0 | `magic` | `[u8; 4]` | 4 | Magic `"LABL"` (`0x4C41424C`) |
| `0x004` | 4 | `version` | `u32` | 4 | Label version (1) |
| `0x008` | 8 | `pack_name` | `[u8; 32]` | 32 | ASCII pack identifier (e.g. `"FEP0"`), space/NUL padded |
| `0x028` | 40 | `creator` | `[u8; 32]` | 32 | Creator string (e.g. `"FEP-INSTALLER"`), space/NUL padded |
| `0x048` | 72 | `creation_timestamp` | `u32` | 4 | Creation time (Universal Time, seconds since 1900-01-01) |
| `0x04C` | 76 | `modification_timestamp` | `u32` | 4 | Modification time (Universal Time) |
| `0x050` | 80 | `cylinders` | `u32` | 4 | Physical cylinders count |
| `0x054` | 84 | `heads` | `u32` | 4 | Heads / tracks per cylinder |
| `0x058` | 88 | `sectors_per_track` | `u32` | 4 | Sectors per track |
| `0x05C` | 92 | `total_pages` | `u32` | 4 | Total Ivory pages (DPNs) on pack |
| `0x060` | 96 | `bytes_per_sector` | `u32` | 4 | Physical sector size: 1280 or 512 |
| `0x064` | 100 | `root_dir_start_dpn` | `u32` | 4 | Start DPN of `>ROOT-DIRECTORY.DIR.1` (typically DPN 1) |
| `0x068` | 104 | `root_dir_length` | `u32` | 4 | Length of root directory in Ivory pages (e.g. 32 pages) |
| `0x06C` | 108 | `free_pages_start_dpn`| `u32` | 4 | Start DPN of `>FREE-PAGES.FEP.1` |
| `0x070` | 112 | `bad_blocks_start_dpn`| `u32` | 4 | Start DPN of `>BAD-BLOCKS.FEP.1` |
| `0x074` | 116 | `seq_num_start_dpn` | `u32` | 4 | Start DPN of `>SEQUENCE-NUMBER.FEP.1` |
| `0x078` | 120 | `kernel_path` | `[u8; 64]` | 64 | Default FEP kernel path (e.g. `">I330-KERNEL.FEP.1"`) |
| `0x0B8` | 184 | `color_startup_path`| `[u8; 64]` | 64 | Optional XL1200 color startup path |
| `0x0F8` | 248 | `reserved` | `[u32; 258]` | 1032 | Zero padding to 320 words / 1,280 bytes |
| **Total** | | | | **1280** | **Exact match for 1 Ivory Page / Sector** |

### 4.2 Timestamp & String Formatting Semantics

1. **Symbolics Universal Time**:
   - Universal Time measures seconds since midnight January 1, 1900 GMT.
   - Unix Epoch measures seconds since midnight January 1, 1970 GMT.
   - Constant delta: **2,208,988,800 seconds** (70 years, 17 leap days: $25,567\text{ days} \times 86,400\text{ s/day}$).
   - $\text{Universal Time} = \text{Unix Time} + 2,208,988,800$.
2. **String Fields**:
   - Encoded as ASCII.
   - Trimmed at first `0x00` (NUL) or trailing ASCII spaces (`0x20`).
   - Writer pads unused tail bytes with `0x00`.

### 4.3 Exact Rust Implementation Design (`src/label.rs`)

```rust
//! Disk label ("LABL") Volume Header definition, serialization, and validation.

use crate::geometry::{DiskGeometry, SECTOR_SIZE_1280, SECTOR_SIZE_512};
use byteorder::{BigEndian, ByteOrder};
use std::io::{Read, Write};
use thiserror::Error;

pub const LABEL_MAGIC: [u8; 4] = *b"LABL";
pub const LABEL_MAGIC_U32: u32 = 0x4C41424C;
pub const LABEL_VERSION_CURRENT: u32 = 1;
pub const LABEL_SIZE_BYTES: usize = 1280;
pub const LABEL_SIZE_WORDS32: usize = 320;
pub const UNIX_TO_UNIVERSAL_TIME_OFFSET: u64 = 2_208_988_800;
pub const DEFAULT_PACK_NAME: &str = "FEP0";
pub const DEFAULT_CREATOR: &str = "FEP-INSTALLER";
pub const DEFAULT_KERNEL_PATH: &str = ">I330-KERNEL.FEP.1";

#[derive(Error, Debug, Clone, PartialEq, Eq)]
pub enum LabelError {
    #[error("Invalid disk label magic: expected {expected:?}, got {actual:?}")]
    InvalidMagic { expected: [u8; 4], actual: [u8; 4] },

    #[error("Unsupported disk label version: expected {expected}, got {actual}")]
    UnsupportedVersion { expected: u32, actual: u32 },

    #[error("Invalid sector size in label: {0} (must be 1280 or 512)")]
    InvalidSectorSize(u32),

    #[error("Geometry mismatch: total_pages={total_pages} != cylinders({cylinders}) * heads({heads}) * spt({spt}) = {expected}")]
    GeometryMismatch {
        total_pages: u32,
        cylinders: u32,
        heads: u32,
        spt: u32,
        expected: u32,
    },

    #[error("Buffer too short: expected {expected} bytes, got {actual}")]
    BufferTooShort { expected: usize, actual: usize },

    #[error("String field overflow: max {max_len} bytes, got {actual_len}")]
    StringOverflow { max_len: usize, actual_len: usize },

    #[error("I/O error during label operation: {0}")]
    Io(String),
}

/// Symbolics Disk Label (Volume Header) occupying DPN 0.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DiskLabel {
    pub magic: [u8; 4],
    pub version: u32,
    pub pack_name: [u8; 32],
    pub creator: [u8; 32],
    pub creation_timestamp: u32,
    pub modification_timestamp: u32,
    pub cylinders: u32,
    pub heads: u32,
    pub sectors_per_track: u32,
    pub total_pages: u32,
    pub bytes_per_sector: u32,
    pub root_dir_start_dpn: u32,
    pub root_dir_length: u32,
    pub free_pages_start_dpn: u32,
    pub bad_blocks_start_dpn: u32,
    pub seq_num_start_dpn: u32,
    pub kernel_path: [u8; 64],
    pub color_startup_path: [u8; 64],
    pub reserved: [u32; 258],
}

impl DiskLabel {
    /// Initialize a brand new DiskLabel for a formatted pack.
    pub fn new(geometry: &DiskGeometry, pack_name: &str) -> Result<Self, LabelError> {
        let mut label = Self {
            magic: LABEL_MAGIC,
            version: LABEL_VERSION_CURRENT,
            pack_name: [0; 32],
            creator: [0; 32],
            creation_timestamp: 0,
            modification_timestamp: 0,
            cylinders: geometry.cylinders,
            heads: geometry.heads,
            sectors_per_track: geometry.sectors_per_track,
            total_pages: geometry.total_pages(),
            bytes_per_sector: geometry.bytes_per_sector,
            root_dir_start_dpn: 1,
            root_dir_length: 32,
            free_pages_start_dpn: 0,
            bad_blocks_start_dpn: 0,
            seq_num_start_dpn: 0,
            kernel_path: [0; 64],
            color_startup_path: [0; 64],
            reserved: [0; 258],
        };

        label.set_pack_name(pack_name)?;
        label.set_creator(DEFAULT_CREATOR)?;
        label.set_kernel_path(DEFAULT_KERNEL_PATH)?;

        let current_ut = Self::unix_to_universal_time(
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .map(|d| d.as_secs())
                .unwrap_or(0),
        );
        label.creation_timestamp = current_ut;
        label.modification_timestamp = current_ut;

        Ok(label)
    }

    /// Convert Unix timestamp (seconds since 1970) to Symbolics Universal Time (seconds since 1900).
    #[inline]
    pub fn unix_to_universal_time(unix_secs: u64) -> u32 {
        (unix_secs + UNIX_TO_UNIVERSAL_TIME_OFFSET) as u32
    }

    /// Convert Symbolics Universal Time to Unix timestamp.
    #[inline]
    pub fn universal_to_unix_time(universal_secs: u32) -> u64 {
        (universal_secs as u64).saturating_sub(UNIX_TO_UNIVERSAL_TIME_OFFSET)
    }

    /// Read pack name as clean ASCII string.
    pub fn pack_name_str(&self) -> String {
        Self::decode_ascii_field(&self.pack_name)
    }

    /// Set pack name string.
    pub fn set_pack_name(&mut self, name: &str) -> Result<(), LabelError> {
        Self::encode_ascii_field(&mut self.pack_name, name)
    }

    /// Read creator as clean ASCII string.
    pub fn creator_str(&self) -> String {
        Self::decode_ascii_field(&self.creator)
    }

    /// Set creator string.
    pub fn set_creator(&mut self, creator: &str) -> Result<(), LabelError> {
        Self::encode_ascii_field(&mut self.creator, creator)
    }

    /// Read kernel path as clean ASCII string.
    pub fn kernel_path_str(&self) -> String {
        Self::decode_ascii_field(&self.kernel_path)
    }

    /// Set kernel path string.
    pub fn set_kernel_path(&mut self, path: &str) -> Result<(), LabelError> {
        Self::encode_ascii_field(&mut self.kernel_path, path)
    }

    /// Read color startup path as clean ASCII string.
    pub fn color_startup_path_str(&self) -> String {
        Self::decode_ascii_field(&self.color_startup_path)
    }

    /// Set color startup path string.
    pub fn set_color_startup_path(&mut self, path: &str) -> Result<(), LabelError> {
        Self::encode_ascii_field(&mut self.color_startup_path, path)
    }

    /// Extract DiskGeometry from this label.
    pub fn geometry(&self) -> DiskGeometry {
        DiskGeometry {
            cylinders: self.cylinders,
            heads: self.heads,
            sectors_per_track: self.sectors_per_track,
            bytes_per_sector: self.bytes_per_sector,
        }
    }

    /// Validate internal label consistency.
    pub fn validate(&self) -> Result<(), LabelError> {
        if self.magic != LABEL_MAGIC {
            return Err(LabelError::InvalidMagic {
                expected: LABEL_MAGIC,
                actual: self.magic,
            });
        }
        if self.version != LABEL_VERSION_CURRENT {
            return Err(LabelError::UnsupportedVersion {
                expected: LABEL_VERSION_CURRENT,
                actual: self.version,
            });
        }
        if self.bytes_per_sector != SECTOR_SIZE_1280 && self.bytes_per_sector != SECTOR_SIZE_512 {
            return Err(LabelError::InvalidSectorSize(self.bytes_per_sector));
        }
        let expected_pages = self.cylinders * self.heads * self.sectors_per_track;
        if self.total_pages != expected_pages {
            return Err(LabelError::GeometryMismatch {
                total_pages: self.total_pages,
                cylinders: self.cylinders,
                heads: self.heads,
                spt: self.sectors_per_track,
                expected: expected_pages,
            });
        }
        Ok(())
    }

    /// Serialize DiskLabel to a 1280-byte Big-Endian buffer.
    pub fn to_bytes(&self) -> [u8; LABEL_SIZE_BYTES] {
        let mut buf = [0u8; LABEL_SIZE_BYTES];

        buf[0..4].copy_from_slice(&self.magic);
        BigEndian::write_u32(&mut buf[4..8], self.version);
        buf[8..40].copy_from_slice(&self.pack_name);
        buf[40..72].copy_from_slice(&self.creator);
        BigEndian::write_u32(&mut buf[72..76], self.creation_timestamp);
        BigEndian::write_u32(&mut buf[76..80], self.modification_timestamp);
        BigEndian::write_u32(&mut buf[80..84], self.cylinders);
        BigEndian::write_u32(&mut buf[84..88], self.heads);
        BigEndian::write_u32(&mut buf[88..92], self.sectors_per_track);
        BigEndian::write_u32(&mut buf[92..96], self.total_pages);
        BigEndian::write_u32(&mut buf[96..100], self.bytes_per_sector);
        BigEndian::write_u32(&mut buf[100..104], self.root_dir_start_dpn);
        BigEndian::write_u32(&mut buf[104..108], self.root_dir_length);
        BigEndian::write_u32(&mut buf[108..112], self.free_pages_start_dpn);
        BigEndian::write_u32(&mut buf[112..116], self.bad_blocks_start_dpn);
        BigEndian::write_u32(&mut buf[116..120], self.seq_num_start_dpn);
        buf[120..184].copy_from_slice(&self.kernel_path);
        buf[184..248].copy_from_slice(&self.color_startup_path);

        for (i, &word) in self.reserved.iter().enumerate() {
            let offset = 248 + i * 4;
            BigEndian::write_u32(&mut buf[offset..offset + 4], word);
        }

        buf
    }

    /// Deserialize DiskLabel from a 1280-byte buffer and validate.
    pub fn from_bytes(buf: &[u8]) -> Result<Self, LabelError> {
        if buf.len() < LABEL_SIZE_BYTES {
            return Err(LabelError::BufferTooShort {
                expected: LABEL_SIZE_BYTES,
                actual: buf.len(),
            });
        }

        let mut magic = [0u8; 4];
        magic.copy_from_slice(&buf[0..4]);
        if magic != LABEL_MAGIC {
            return Err(LabelError::InvalidMagic {
                expected: LABEL_MAGIC,
                actual: magic,
            });
        }

        let version = BigEndian::read_u32(&buf[4..8]);
        if version != LABEL_VERSION_CURRENT {
            return Err(LabelError::UnsupportedVersion {
                expected: LABEL_VERSION_CURRENT,
                actual: version,
            });
        }

        let mut pack_name = [0u8; 32];
        pack_name.copy_from_slice(&buf[8..40]);

        let mut creator = [0u8; 32];
        creator.copy_from_slice(&buf[40..72]);

        let creation_timestamp = BigEndian::read_u32(&buf[72..76]);
        let modification_timestamp = BigEndian::read_u32(&buf[76..80]);
        let cylinders = BigEndian::read_u32(&buf[80..84]);
        let heads = BigEndian::read_u32(&buf[84..88]);
        let sectors_per_track = BigEndian::read_u32(&buf[88..92]);
        let total_pages = BigEndian::read_u32(&buf[92..96]);
        let bytes_per_sector = BigEndian::read_u32(&buf[96..100]);
        let root_dir_start_dpn = BigEndian::read_u32(&buf[100..104]);
        let root_dir_length = BigEndian::read_u32(&buf[104..108]);
        let free_pages_start_dpn = BigEndian::read_u32(&buf[108..112]);
        let bad_blocks_start_dpn = BigEndian::read_u32(&buf[112..116]);
        let seq_num_start_dpn = BigEndian::read_u32(&buf[116..120]);

        let mut kernel_path = [0u8; 64];
        kernel_path.copy_from_slice(&buf[120..184]);

        let mut color_startup_path = [0u8; 64];
        color_startup_path.copy_from_slice(&buf[184..248]);

        let mut reserved = [0u32; 258];
        for i in 0..258 {
            let offset = 248 + i * 4;
            reserved[i] = BigEndian::read_u32(&buf[offset..offset + 4]);
        }

        let label = Self {
            magic,
            version,
            pack_name,
            creator,
            creation_timestamp,
            modification_timestamp,
            cylinders,
            heads,
            sectors_per_track,
            total_pages,
            bytes_per_sector,
            root_dir_start_dpn,
            root_dir_length,
            free_pages_start_dpn,
            bad_blocks_start_dpn,
            seq_num_start_dpn,
            kernel_path,
            color_startup_path,
            reserved,
        };

        label.validate()?;
        Ok(label)
    }

    /// Read label directly from an I/O stream.
    pub fn read_from<R: Read>(reader: &mut R) -> Result<Self, LabelError> {
        let mut buf = [0u8; LABEL_SIZE_BYTES];
        reader
            .read_exact(&mut buf)
            .map_err(|e| LabelError::Io(e.to_string()))?;
        Self::from_bytes(&buf)
    }

    /// Write label directly to an I/O stream.
    pub fn write_to<W: Write>(&self, writer: &mut W) -> Result<(), LabelError> {
        let bytes = self.to_bytes();
        writer
            .write_all(&bytes)
            .map_err(|e| LabelError::Io(e.to_string()))?;
        Ok(())
    }

    fn decode_ascii_field(buf: &[u8]) -> String {
        let end = buf
            .iter()
            .position(|&b| b == 0)
            .unwrap_or(buf.len());
        let slice = &buf[..end];
        let trimmed = match std::str::from_utf8(slice) {
            Ok(s) => s.trim_end(),
            Err(_) => return String::from_utf8_lossy(slice).trim_end().to_string(),
        };
        trimmed.to_string()
    }

    fn encode_ascii_field(buf: &mut [u8], value: &str) -> Result<(), LabelError> {
        let bytes = value.as_bytes();
        if bytes.len() > buf.len() {
            return Err(LabelError::StringOverflow {
                max_len: buf.len(),
                actual_len: bytes.len(),
            });
        }
        buf.fill(0);
        buf[..bytes.len()].copy_from_slice(bytes);
        Ok(())
    }
}
```

---

## 5. Block Header Module Specification (`src/block.rs`)

### 5.1 FEP Block Layout & Checkwords

Every allocated data block in the FEP filesystem (from DPN 1 onward) begins with a 20-byte `FepBlockHeader`, leaving 1,260 bytes of payload.

```text
+-----------------------------------------------------------------------------------------+
|                                1280-Byte FEP Block                                      |
| +-----------------------------------------------------+ +-----------------------------+ |
| | FepBlockHeader (20 Bytes / 5 u32 words)             | | Payload Data (1260 Bytes)   | |
| | [0x000] magic: "FEPF" (0x46455046)                  | | (315 u32 words)             | |
| | [0x004] sequence_number                             | |                             | |
| | [0x008] block_index_in_file                         | |                             | |
| | [0x00C] checkword_a: 0x555C0F55                     | |                             | |
| | [0x010] checkword_b: 0xAA9DF8AA                     | |                             | |
| +-----------------------------------------------------+ +-----------------------------+ |
+-----------------------------------------------------------------------------------------+
```

#### Checkwords Rationale
- **Checkword A**: `0x555C0F55` (`0b01010101_01011100_00001111_01010101`)
- **Checkword B**: `0xAA9DF8AA` (`0b10101010_10011101_11111000_10101010`)
These checkwords feature alternating bit patterns specifically designed by Symbolics hardware engineers to detect:
1. Floating or stuck SCSI data bus lines (`0x00000000` or `0xFFFFFFFF`).
2. Bit inversions across 8-bit bus boundaries.
3. Media sector read faults or misdirected disk seek DMA transfers.

### 5.2 Exact Rust Implementation Design (`src/block.rs`)

```rust
//! FEP filesystem block header ("FEPF"), checkword verification, and 1280-byte sector wrapper.

use byteorder::{BigEndian, ByteOrder};
use thiserror::Error;

pub const FEPF_MAGIC: [u8; 4] = *b"FEPF";
pub const FEPF_MAGIC_U32: u32 = 0x46455046;
pub const CHECKWORD_A: u32 = 0x555C_0F55;
pub const CHECKWORD_B: u32 = 0xAA9D_F8AA;
pub const BLOCK_SIZE: usize = 1280;
pub const HEADER_SIZE: usize = 20;
pub const PAYLOAD_SIZE: usize = 1260; // BLOCK_SIZE - HEADER_SIZE
pub const WORDS32_PER_BLOCK: usize = 320;
pub const WORDS32_HEADER: usize = 5;
pub const WORDS32_PAYLOAD: usize = 315;

#[derive(Error, Debug, Clone, PartialEq, Eq)]
pub enum BlockError {
    #[error("Invalid FEP block magic: expected {expected:?}, got {actual:?}")]
    InvalidMagic { expected: [u8; 4], actual: [u8; 4] },

    #[error("Checkword A mismatch: expected 0x{expected:08X}, got 0x{actual:08X}")]
    CheckwordAMismatch { expected: u32, actual: u32 },

    #[error("Checkword B mismatch: expected 0x{expected:08X}, got 0x{actual:08X}")]
    CheckwordBMismatch { expected: u32, actual: u32 },

    #[error("Sequence number mismatch: expected {expected}, got {actual}")]
    SequenceMismatch { expected: u32, actual: u32 },

    #[error("Block index mismatch: expected {expected}, got {actual}")]
    IndexMismatch { expected: u32, actual: u32 },

    #[error("Buffer too short: expected {expected} bytes, got {actual}")]
    BufferTooShort { expected: usize, actual: usize },

    #[error("Payload overflow: max {max} bytes, attempted {attempted}")]
    PayloadOverflow { max: usize, attempted: usize },
}

/// 20-byte FEP block header identifying a valid allocated filesystem block.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FepBlockHeader {
    pub magic: [u8; 4],
    pub sequence_number: u32,
    pub block_index_in_file: u32,
    pub checkword_a: u32,
    pub checkword_b: u32,
}

impl FepBlockHeader {
    /// Construct a valid header for a given file sequence number and block index.
    pub fn new(sequence_number: u32, block_index_in_file: u32) -> Self {
        Self {
            magic: FEPF_MAGIC,
            sequence_number,
            block_index_in_file,
            checkword_a: CHECKWORD_A,
            checkword_b: CHECKWORD_B,
        }
    }

    /// Serialize header to 20 Big-Endian bytes.
    pub fn to_bytes(&self) -> [u8; HEADER_SIZE] {
        let mut buf = [0u8; HEADER_SIZE];
        buf[0..4].copy_from_slice(&self.magic);
        BigEndian::write_u32(&mut buf[4..8], self.sequence_number);
        BigEndian::write_u32(&mut buf[8..12], self.block_index_in_file);
        BigEndian::write_u32(&mut buf[12..16], self.checkword_a);
        BigEndian::write_u32(&mut buf[16..20], self.checkword_b);
        buf
    }

    /// Deserialize header from a buffer slice.
    pub fn from_bytes(buf: &[u8]) -> Result<Self, BlockError> {
        if buf.len() < HEADER_SIZE {
            return Err(BlockError::BufferTooShort {
                expected: HEADER_SIZE,
                actual: buf.len(),
            });
        }

        let mut magic = [0u8; 4];
        magic.copy_from_slice(&buf[0..4]);
        let sequence_number = BigEndian::read_u32(&buf[4..8]);
        let block_index_in_file = BigEndian::read_u32(&buf[8..12]);
        let checkword_a = BigEndian::read_u32(&buf[12..16]);
        let checkword_b = BigEndian::read_u32(&buf[16..20]);

        let header = Self {
            magic,
            sequence_number,
            block_index_in_file,
            checkword_a,
            checkword_b,
        };

        header.validate()?;
        Ok(header)
    }

    /// Validate magic and checkwords.
    pub fn validate(&self) -> Result<(), BlockError> {
        if self.magic != FEPF_MAGIC {
            return Err(BlockError::InvalidMagic {
                expected: FEPF_MAGIC,
                actual: self.magic,
            });
        }
        if self.checkword_a != CHECKWORD_A {
            return Err(BlockError::CheckwordAMismatch {
                expected: CHECKWORD_A,
                actual: self.checkword_a,
            });
        }
        if self.checkword_b != CHECKWORD_B {
            return Err(BlockError::CheckwordBMismatch {
                expected: CHECKWORD_B,
                actual: self.checkword_b,
            });
        }
        Ok(())
    }

    /// Validate header against expected sequence number and block index.
    pub fn validate_for_file(
        &self,
        expected_sequence: u32,
        expected_index: u32,
    ) -> Result<(), BlockError> {
        self.validate()?;
        if self.sequence_number != expected_sequence {
            return Err(BlockError::SequenceMismatch {
                expected: expected_sequence,
                actual: self.sequence_number,
            });
        }
        if self.block_index_in_file != expected_index {
            return Err(BlockError::IndexMismatch {
                expected: expected_index,
                actual: self.block_index_in_file,
            });
        }
        Ok(())
    }
}

/// 1,280-byte container wrapping a 20-byte header and 1,260 bytes of payload.
#[derive(Clone, PartialEq, Eq)]
pub struct FepBlock {
    pub header: FepBlockHeader,
    pub payload: [u8; PAYLOAD_SIZE],
}

impl FepBlock {
    /// Create a zero-initialized block with valid header.
    pub fn new(sequence_number: u32, block_index_in_file: u32) -> Self {
        Self {
            header: FepBlockHeader::new(sequence_number, block_index_in_file),
            payload: [0u8; PAYLOAD_SIZE],
        }
    }

    /// Create a block initialized from a data slice (up to 1,260 bytes).
    pub fn from_payload(
        sequence_number: u32,
        block_index_in_file: u32,
        data: &[u8],
    ) -> Result<Self, BlockError> {
        if data.len() > PAYLOAD_SIZE {
            return Err(BlockError::PayloadOverflow {
                max: PAYLOAD_SIZE,
                attempted: data.len(),
            });
        }
        let mut block = Self::new(sequence_number, block_index_in_file);
        block.payload[..data.len()].copy_from_slice(data);
        Ok(block)
    }

    /// Serialize entire 1,280-byte block.
    pub fn to_bytes(&self) -> [u8; BLOCK_SIZE] {
        let mut buf = [0u8; BLOCK_SIZE];
        buf[0..HEADER_SIZE].copy_from_slice(&self.header.to_bytes());
        buf[HEADER_SIZE..BLOCK_SIZE].copy_from_slice(&self.payload);
        buf
    }

    /// Deserialize entire 1,280-byte block.
    pub fn from_bytes(buf: &[u8]) -> Result<Self, BlockError> {
        if buf.len() < BLOCK_SIZE {
            return Err(BlockError::BufferTooShort {
                expected: BLOCK_SIZE,
                actual: buf.len(),
            });
        }
        let header = FepBlockHeader::from_bytes(&buf[0..HEADER_SIZE])?;
        let mut payload = [0u8; PAYLOAD_SIZE];
        payload.copy_from_slice(&buf[HEADER_SIZE..BLOCK_SIZE]);
        Ok(Self { header, payload })
    }

    /// Decode the 1,280-byte block into 320 32-bit words (Big-Endian).
    pub fn to_words32(&self) -> [u32; WORDS32_PER_BLOCK] {
        let bytes = self.to_bytes();
        let mut words = [0u32; WORDS32_PER_BLOCK];
        for (i, word) in words.iter_mut().enumerate() {
            *word = BigEndian::read_u32(&bytes[i * 4..(i + 1) * 4]);
        }
        words
    }
}
```

---

## 6. Unified Error Architecture (`src/error.rs`)

To allow ergonomic `?` propagation across `ivory-disk`, define a unified `DiskError`:

```rust
//! Unified error type for ivory-disk crate.

use crate::block::BlockError;
use crate::geometry::GeometryError;
use crate::label::LabelError;
use thiserror::Error;

#[derive(Error, Debug)]
pub enum DiskError {
    #[error("Geometry error: {0}")]
    Geometry(#[from] GeometryError),

    #[error("Label error: {0}")]
    Label(#[from] LabelError),

    #[error("Block error: {0}")]
    Block(#[from] BlockError),

    #[error("Directory error: {0}")]
    Directory(String),

    #[error("Filesystem error: {0}")]
    Filesystem(String),

    #[error("Kernel error: {0}")]
    Kernel(String),

    #[error("I/O error: {0}")]
    Io(#[from] std::io::Error),
}
```

---

## 7. Inter-Module Contracts & Peer Explorer Alignment

```
                                  +-----------------------+
                                  |    crates/ivory-disk  |
                                  +-----------------------+
                                              |
                     +------------------------+------------------------+
                     |                        |                        |
         [Explorer 1 (Foundations)]  [Explorer 2 (FS & Dir)]  [Explorer 3 (Kernel & CLI)]
         +------------------------+  +---------------------+  +-------------------------+
         | src/geometry.rs        |  | src/dir.rs          |  | src/kernel.rs           |
         |  - 1280-byte sectors   |  |  - FepDirEntry (64B)|  |  - 49,019 words kernel  |
         |  - DPN <-> LBA <-> CHS |  |  - DataMapExtent    |  |  - 5-byte packing check |
         | src/label.rs           |  | src/fs.rs           |  |  - boot vector 0o7775...|
         |  - "LABL" DPN 0 (1280B)|  |  - >ROOT-DIRECTORY  |  | src/main.rs (CLI)       |
         | src/block.rs           |  |  - >FREE-PAGES      |  |  - format, add-kernel   |
         |  - "FEPF" checkwords   |  |  - >SEQUENCE-NUMBER |  |  - add-file, ls, verify |
         |  - 1280B FepBlock      |  |                     |  |                         |
         +------------------------+  +---------------------+  +-------------------------+
                     \                        |                        /
                      \                       |                       /
                       +----------------------+----------------------+
                                              |
                                              v
                              +-------------------------------+
                              | Storage Subsystem Integration |
                              | (crates/xl1200-emu)           |
                              |  - scsi_wd33c93.rs (M2)       |
                              |  - bus.rs / PMA Zone 31 (M4)  |
                              +-------------------------------+
```

1. **Alignment with Explorer 2 (`dir.rs`, `fs.rs`)**:
   - Explorer 2's `DataMapExtent { n_blocks, start_dpn }` directly references `DPN` indices defined by `src/geometry.rs`.
   - Explorer 2's filesystem read/write routines wrap payloads into `src/block.rs`'s `FepBlock`, maintaining sequence numbers obtained from `>SEQUENCE-NUMBER.FEP.1`.
   - `DiskLabel` maintains `root_dir_start_dpn` (typically 1) and `root_dir_length` (e.g. 32 pages), which Explorer 2 initializes upon format.
2. **Alignment with Explorer 3 (`kernel.rs`, `main.rs`)**:
   - `DiskLabel.kernel_path` stores the default boot string (e.g. `">I330-KERNEL.FEP.1"`). The CLI `add-kernel --set-default` command modifies this field.
   - `kernel.rs` splits the 49,019 words of `IFEP-Kernel` (245,095 bytes) into 1,260-byte payload chunks across $\lceil 245,095 / 1,260 \rceil = 195$ `FepBlock`s.
3. **Alignment with M2 SCSI Subsystem (`scsi_wd33c93.rs`)**:
   - The Western Digital WD33C93 SCSI controller operates in 1,280-byte sector mode. When the FEP ROM issues SCSI `READ(10)` or `READ(6)` commands with LBA $K$, the emulator maps directly:
     $$\text{byte\_offset} = K \times 1,280$$
     and DMA-transfers the full 1,280-byte sector directly into guest RAM.

---

## 8. Concrete Implementation Recommendations for Worker

When implementing `crates/ivory-disk` in Phase 1:
1. **Directory Setup**: Create `crates/ivory-disk/src/` and `crates/ivory-disk/tests/`.
2. **Workspace Registration**: Add `"crates/ivory-disk"` to `members` in root `/home/pl/projects/ivory/Cargo.toml`.
3. **Write `Cargo.toml`**: Use the manifest specified in Section 2.2.
4. **Implement in Order**:
   - First: `src/error.rs` and `src/geometry.rs`. Add comprehensive unit tests in `src/geometry.rs` verifying DPN, LBA, and CHS boundary checks.
   - Second: `src/label.rs`. Verify `std::mem::size_of::<DiskLabel>() == 1280` and round-trip serialization `to_bytes` $\to$ `from_bytes`.
   - Third: `src/block.rs`. Verify `std::mem::size_of::<FepBlockHeader>() == 20` and `FepBlock::to_bytes().len() == 1280`, testing checkword validation and sequence number matching.
   - Fourth: `src/lib.rs` exporting all foundational structs.
5. **Validation Suite**:
   Run:
   ```bash
   nix develop --command cargo test -p ivory-disk
   ```
   Ensure 100% clean compilation without warnings or unsafe pointer transmutation.
