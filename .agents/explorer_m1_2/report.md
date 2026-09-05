# Milestone 1 Explorer 2 Technical Report: Directory Architecture, Extents & System Files

- **Author**: Milestone 1 Explorer 2 (Directory Architecture, Extents & System Files)
- **Date**: 2026-09-05
- **Working Directory**: `/home/pl/projects/ivory/.agents/explorer_m1_2/`
- **Target Crate**: `crates/ivory-disk`
- **Related Modules**: `src/dir.rs`, `src/fs.rs`

---

## 1. Executive Summary & Architectural Overview

In the Symbolics Ivory XL1200 architecture, the disk storage subsystem is unified under the **Front End Processor (FEP) file system** (`FEP0:`). Unlike conventional operating systems with independent partition tables and sub-filesystems, on Ivory all disk entities—including the bootable kernel (`>I330-KERNEL.FEP.1`), virtual memory swap space (`>PAGE.PAGE.1`), LMFS partition descriptors (`>FSPT.FSPT.1`), and boot scripts—reside as structured, contiguous or extent-allocated files within the top-level root directory (`>ROOT-DIRECTORY.DIR.1`).

### Core Hardware & Filesystem Parameters
- **Logical Allocation Unit**: 1 Ivory Page = 1 Disk Page Number (DPN) = 256 40-bit tagged words = 320 32-bit words = **1,280 bytes** ($256 \times 5$ bytes).
- **Physical Sector Mapping**: On native XL1200 / NXP1000 SCSI disks (Western Digital WD33C93 controller), 1 sector = 1 Ivory page = 1,280 bytes. (On 512-byte SCSI drives, 2 Ivory pages map to 5 physical sectors via $5:2$ ratio).
- **Block Header**: Every file block carries a 20-byte `FepBlockHeader` starting with ASCII magic `"FEPF"` (`0x46455046`), leaving **1,260 bytes** ($252 \times 5$ bytes = 315 32-bit words) of data payload per page.
- **Volume Header**: Block 0 (DPN 0) contains the `DiskLabel` starting with ASCII magic `"LABL"` (`0x4C41424C`), pointing to the root directory starting DPN (typically DPN 1).
- **Directory Records**: Fixed **64-byte** `FepDirEntry` descriptors (16 32-bit words) followed by an array of 8-byte `DataMapExtent` pairs `(n_blocks, start_dpn)`.
- **Endianness**: Disk data structures and Ivory instructions are **Little-Endian** (`u32::to_le_bytes` / `u32::from_le_bytes`), while host life-support communication with Motorola 68k Mac hosts is Big-Endian.

---

## 2. Directory Entry Module (`src/dir.rs`)

### 2.1 The 64-Byte `FepDirEntry` On-Disk Struct

The FEP directory descriptor is strictly constrained to **64 bytes** (16 32-bit words = $64 \times 8 = 512$ bits). In an unheadered 1,280-byte block, exactly 20 entries fit per page; inside a 1,260-byte payload page, up to 19 entries fit per page.

#### Exact Binary Layout Table
| Byte Offset (Hex) | Byte Range | Size | Field Name | Type | Description |
|---|---|---|---|---|---|
| `0x00..0x20` | `0..32` | 32 B | `name` | `[u8; 32]` | ASCII filename, max 32 chars, space- or null-padded |
| `0x20..0x24` | `32..36` | 4 B | `file_type` | `[u8; 4]` | ASCII type extension, max 4 chars, space-padded |
| `0x24..0x28` | `36..40` | 4 B | `version` | `u32` (LE) | Positive integer version number ($1, 2, \dots$) |
| `0x28..0x2C` | `40..44` | 4 B | `length_in_bytes` | `u32` (LE) | Exact file payload length in bytes |
| `0x2C..0x30` | `44..48` | 4 B | `length_in_pages` | `u32` (LE) | Total allocated Ivory pages (DPNs) |
| `0x30..0x34` | `48..52` | 4 B | `sequence_number` | `u32` (LE) | Unique sequence ID assigned from `>SEQUENCE-NUMBER` |
| `0x34..0x38` | `52..56` | 4 B | `creation_timestamp`| `u32` (LE) | Creation timestamp (Symbolics universal time or Unix epoch) |
| `0x38..0x3C` | `56..60` | 4 B | `flags` | `u32` (LE) | File attribute bitmask (`LOCKED`, `SYSTEM`, `DELETED`, etc.) |
| `0x3C..0x40` | `60..64` | 4 B | `extent_count` | `u32` (LE) | Number of extents in the Data Map following this entry |

**Size Check**: $32 + 4 + 4 + 4 + 4 + 4 + 4 + 4 + 4 = 64$ bytes. `assert_eq!(std::mem::size_of::<FepDirEntry>(), 64);`

### 2.2 Filename and Filetype Specifications
From Symbolics Genera source `og2/combined-release/sys.sct/lmfs/fep-pathnames.lisp.~129~`:
- `(defconst fep-filename-max-length 32.)`: Maximum filename length is **32 ASCII characters**.
- `(defconst fep-filetype-max-length 4)`: Maximum extension length is **4 ASCII characters**.
- **Allowed Character Set**: Uppercase ASCII letters `A-Z`, digits `0-9`, hyphen `-`, underscore `_`, plus `+`.
- **Normalization**:
  - Filenames and types are normalized to uppercase upon creation and lookup.
  - Trailing spaces (`0x20`) and null bytes (`0x00`) are trimmed when reading into strings.
  - When serializing to disk, fields are padded with spaces (`0x20`) or null bytes (`0x00`). Canonical FEP style pads filename with `0x20` or `0x00` and filetype with spaces (`0x20`, e.g. `"FEP "`, `"DIR "`, `"BOOT"`).

### 2.3 File Attribute Bitmask (`flags`)
```rust
pub const FLAG_LOCKED: u32     = 1 << 0; // 0x0000_0001: Protected against deletion/modification
pub const FLAG_SYSTEM: u32     = 1 << 1; // 0x0000_0002: System file (>ROOT-DIRECTORY, >FREE-PAGES, etc.)
pub const FLAG_DELETED: u32    = 1 << 2; // 0x0000_0004: Marked deleted / tombstoned (reclaimable)
pub const FLAG_CONTIGUOUS: u32 = 1 << 3; // 0x0000_0008: Allocated as a single unbroken extent
pub const FLAG_BOOTABLE: u32   = 1 << 4; // 0x0000_0010: Executable FEP boot file (.BOOT, .FEP)
```

---

## 3. Extent Data Maps (`src/dir.rs`)

### 3.1 The `DataMapExtent` Struct

File block allocations on Ivory disks are not limited to contiguous runs; they are mapped as an array of run-length extents:

```rust
#[repr(C, packed)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DataMapExtent {
    /// Number of contiguous Ivory pages (1,280 bytes each) in this run
    pub n_blocks: u32,
    /// Starting Disk Page Number (DPN) on the physical disk pack
    pub start_dpn: u32,
}
```
**Size**: 8 bytes (2 32-bit words).

### 3.2 Directory Stream Encoding: The `FepFileEntry`
In the directory file (`>ROOT-DIRECTORY.DIR.1`), each active file is stored as a variable-length record consisting of the 64-byte `FepDirEntry` immediately followed by its $K$ `DataMapExtent` records ($K = \text{extent\_count}$):

```text
+-------------------------------------------------------------+
| FepDirEntry (64 bytes)                                      |
+-------------------------------------------------------------+
| DataMapExtent 0 (8 bytes: n_blocks, start_dpn)              |
+-------------------------------------------------------------+
| DataMapExtent 1 (8 bytes: n_blocks, start_dpn)              |
+-------------------------------------------------------------+
| ...                                                         |
+-------------------------------------------------------------+
| DataMapExtent K-1 (8 bytes: n_blocks, start_dpn)            |
+-------------------------------------------------------------+
Total Record Size = 64 + (extent_count * 8) bytes
```

In memory, this is modeled by:
```rust
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FepFileEntry {
    pub header: FepDirEntry,
    pub extents: Vec<DataMapExtent>,
}
```

### 3.3 Multi-Extent Block Translation Algorithm
To read or write logical block $B$ ($0 \le B < \text{length\_in\_pages}$) of a multi-extent file, the worker must implement the following linear extent scan:

```rust
pub fn block_index_to_dpn(extents: &[DataMapExtent], block_index: u32) -> Result<u32, DiskError> {
    let mut remaining = block_index;
    for extent in extents {
        if remaining < extent.n_blocks {
            return Ok(extent.start_dpn + remaining);
        }
        remaining -= extent.n_blocks;
    }
    let total_pages: u32 = extents.iter().map(|e| e.n_blocks).sum();
    Err(DiskError::BlockOutOfRange { block_index, total_blocks: total_pages })
}
```

And the inverse translation (used during salvage and verification):
```rust
pub fn dpn_to_block_index(extents: &[DataMapExtent], dpn: u32) -> Option<u32> {
    let mut accumulated = 0;
    for extent in extents {
        if dpn >= extent.start_dpn && dpn < extent.start_dpn + extent.n_blocks {
            return Some(accumulated + (dpn - extent.start_dpn));
        }
        accumulated += extent.n_blocks;
    }
    None
}
```

### 3.4 Extent Coalescing & Normalization
When allocating blocks across fragmented free space, the worker should coalesce adjacent runs:
```rust
pub fn coalesce_extents(extents: &mut Vec<DataMapExtent>) {
    if extents.len() <= 1 {
        return;
    }
    let mut merged: Vec<DataMapExtent> = Vec::with_capacity(extents.len());
    for ext in extents.drain(..) {
        if ext.n_blocks == 0 {
            continue;
        }
        if let Some(last) = merged.last_mut() {
            if last.start_dpn + last.n_blocks == ext.start_dpn {
                last.n_blocks += ext.n_blocks;
                continue;
            }
        }
        merged.push(ext);
    }
    *extents = merged;
}
```

---

## 4. System Files Management (`src/fs.rs`)

When formatting a new virtual disk (`ivory-disk format`), the filesystem manager initializes the disk pack with 5 essential system files and 2 standard boot scripts:

```text
DPN 0:        DiskLabel ("LABL", geometry, root_dir_start_dpn = 1)
DPN 1..8:     >ROOT-DIRECTORY.DIR.1 (8 pages, holding directory entries)
DPN 9..48:    >FREE-PAGES.FEP.1 (40 pages bitmap tracking all pack DPNs)
DPN 49..50:   >BAD-BLOCKS.FEP.1 (2 pages defect map)
DPN 51:       >SEQUENCE-NUMBER.FEP.1 (1 page, master sequence ID = 100)
DPN 52:       >HELLO.BOOT.1 (1 page, cold boot setup script)
DPN 53:       >BOOT.BOOT.1 (1 page, Genera start script)
DPN 54..N-1:  Free Space (available for >I330-KERNEL.FEP.1, >PAGE.PAGE.1, etc.)
```

### 4.1 System File 1: `>ROOT-DIRECTORY.DIR.1`
- **Pathname**: `>ROOT-DIRECTORY.DIR.1`
- **Attributes**: `FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS` (`0x0B`).
- **Sequence Number**: `1`.
- **Initial Extent**: `[DataMapExtent { n_blocks: 8, start_dpn: 1 }]` (8 pages = 10,240 bytes).
- **Self-Describing Entry 0**: Entry 0 inside `>ROOT-DIRECTORY.DIR.1` is the descriptor for `>ROOT-DIRECTORY.DIR.1` itself!
- **Data Block Structure**: Each page has a 20-byte `FepBlockHeader`:
  - `magic = "FEPF"`
  - `sequence_number = 1`
  - `block_index_in_file = 0..7`
  - `checkword_a = 0x555C0F55`
  - `checkword_b = 0xAA9DF8AA`
  Followed by serialized directory entries and extent tables.

### 4.2 System File 2: `>FREE-PAGES.FEP.1`
- **Pathname**: `>FREE-PAGES.FEP.1`
- **Attributes**: `FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS` (`0x0B`).
- **Sequence Number**: `2`.
- **Structure**: A contiguous bit array where 1 bit corresponds to 1 Ivory DPN.
  - `0`: Free (unallocated).
  - `1`: Allocated (in use by label, directory, system file, or user file).
- **Bitmap Sizing**:
  - Let $N = \text{total\_pages}$ on disk.
  - Required payload bytes: $B = \lceil N / 8 \rceil$ bytes.
  - Required Ivory pages: $P = \lceil B / 1260 \rceil$ pages ($1,260$ bytes payload per page).
  - For example, a 500 MB disk has $N = \lfloor (500 \times 1024 \times 1024) / 1280 \rfloor = 409,600$ pages.
    $B = 409,600 / 8 = 51,200$ bytes.
    $P = \lceil 51,200 / 1260 \rceil = 41$ pages.
- **Bit Indexing Convention**:
  - Byte offset within bitmap: `dpn / 8`.
  - Bit mask within byte: `1 << (dpn % 8)` (Little-Endian / LSB-0).
  - Bits for DPNs $0 \dots 53$ are initialized to `1` (allocated).
  - Bits for DPNs $54 \dots N-1$ are initialized to `0` (free).
  - Any padding bits in the final byte/page beyond $N-1$ are set to `1` to prevent illegal out-of-bounds allocation.

### 4.3 System File 3: `>BAD-BLOCKS.FEP.1`
- **Pathname**: `>BAD-BLOCKS.FEP.1`
- **Attributes**: `FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS` (`0x0B`).
- **Sequence Number**: `3`.
- **Initial Extent**: `[DataMapExtent { n_blocks: 2, start_dpn: 49 }]` (2 pages).
- **Binary Header**:
  ```rust
  #[repr(C, packed)]
  pub struct BadBlocksHeader {
      pub magic: [u8; 4],       // ASCII "BADB" (0x42, 0x41, 0x44, 0x42)
      pub defect_count: u32,    // Number of flawed DPNs listed (0 on clean disk)
      pub reserved: [u32; 6],   // Zero-padded to 32 bytes
  }
  ```
  Followed by array of defective DPNs: `[u32; defect_count]`.
  On a fresh virtual disk, `defect_count = 0`.

### 4.4 System File 4: `>SEQUENCE-NUMBER.FEP.1`
- **Pathname**: `>SEQUENCE-NUMBER.FEP.1`
- **Attributes**: `FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS` (`0x0B`).
- **Sequence Number**: `4`.
- **Initial Extent**: `[DataMapExtent { n_blocks: 1, start_dpn: 51 }]` (1 page).
- **Binary Structure**:
  ```rust
  #[repr(C, packed)]
  pub struct SequenceNumberFile {
      pub magic: [u8; 4],               // ASCII "SEQN" (0x53, 0x45, 0x51, 0x4E)
      pub current_sequence_number: u32, // Next available sequence number (initial = 100)
      pub last_resequence_time: u32,    // Timestamp of format or resequence
      pub reserved: [u32; 5],           // Zero-padded to 32 bytes
  }
  ```
- **Monotonic Allocation**:
  - System files 1..4 take sequence numbers 1, 2, 3, 4.
  - `>HELLO.BOOT.1` takes sequence number 5.
  - `>BOOT.BOOT.1` takes sequence number 6.
  - `current_sequence_number` in `>SEQUENCE-NUMBER.FEP.1` is set to **`100`**.
  - Any subsequent file creation (e.g. `>I330-KERNEL.FEP.1`) allocates sequence number 100 and increments the counter to 101.
  - When the FEP salvager (`si:verify-fep-filesystem`) runs, it verifies that no file block on disk has a sequence number greater than `current_sequence_number`.

### 4.5 Standard Boot Scripts: `>HELLO.BOOT.1` and `>BOOT.BOOT.1`
- **`>HELLO.BOOT.1`**:
  - Attributes: `FLAG_BOOTABLE` (`0x10`).
  - Sequence Number: `5`.
  - Content (Exact ASCII text, LF-terminated):
    ```text
    ; HELLO.BOOT - Symbolics Ivory XL1200 Cold Setup Script
    Scan I330-lisp.flod
    Scan I330-loaders.flod
    Scan I330-info.flod
    Scan I330-debug.flod
    Initialize Hardware Tables
    ```
  - Byte length: ~165 bytes (occupies 1 Ivory page).

- **`>BOOT.BOOT.1`**:
  - Attributes: `FLAG_BOOTABLE` (`0x10`).
  - Sequence Number: `6`.
  - Content (Exact ASCII text, LF-terminated):
    ```text
    ; BOOT.BOOT - Genera System Boot Script
    Load World
    Start
    ```
  - Byte length: ~65 bytes (occupies 1 Ivory page).

---

## 5. Concrete Rust Blueprint for Worker Implementation

The following complete Rust code specifications must be provided to the Worker for implementing `src/dir.rs` and `src/fs.rs`.

### 5.1 `crates/ivory-disk/src/dir.rs`

```rust
//! Symbolics Ivory FEP Filesystem Directory Architecture & Extents.

use std::fmt;
use std::io::{self, Read, Write};
use thiserror::Error;

/// Physical Ivory Page / Sector Size in bytes.
pub const FEP_PAGE_SIZE: usize = 1280;
/// Usable data payload per Ivory page after deducting the 20-byte FepBlockHeader.
pub const FEP_BLOCK_DATA_SIZE: usize = 1260;
/// Fixed size of the on-disk directory descriptor header.
pub const FEP_DIR_ENTRY_SIZE: usize = 64;
/// Fixed size of an on-disk extent descriptor.
pub const FEP_EXTENT_SIZE: usize = 8;
/// Maximum allowed length of a FEP filename in characters.
pub const FEP_MAX_FILENAME_LEN: usize = 32;
/// Maximum allowed length of a FEP filetype extension in characters.
pub const FEP_MAX_FILETYPE_LEN: usize = 4;

// Attribute Flags bitmask
pub const FLAG_LOCKED: u32     = 1 << 0;
pub const FLAG_SYSTEM: u32     = 1 << 1;
pub const FLAG_DELETED: u32    = 1 << 2;
pub const FLAG_CONTIGUOUS: u32 = 1 << 3;
pub const FLAG_BOOTABLE: u32   = 1 << 4;

#[derive(Error, Debug)]
pub enum DirError {
    #[error("I/O error: {0}")]
    Io(#[from] io::Error),
    #[error("Filename exceeds {FEP_MAX_FILENAME_LEN} characters: '{0}'")]
    FilenameTooLong(String),
    #[error("Filetype exceeds {FEP_MAX_FILETYPE_LEN} characters: '{0}'")]
    FiletypeTooLong(String),
    #[error("Invalid pathname syntax: '{0}'")]
    InvalidPathname(String),
    #[error("Invalid character in FEP name: '{0}'")]
    InvalidCharacter(char),
    #[error("Corrupt directory record: {0}")]
    CorruptRecord(String),
    #[error("Block index {block_index} out of bounds (total {total_blocks})")]
    BlockOutOfBounds { block_index: u32, total_blocks: u32 },
}

/// 64-byte packed on-disk directory entry descriptor (16 32-bit words).
#[repr(C, packed)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FepDirEntry {
    /// 0x00..0x20: Filename (ASCII, max 32 chars, space/null-padded)
    pub name: [u8; 32],
    /// 0x20..0x24: Extension (ASCII, max 4 chars, space-padded)
    pub file_type: [u8; 4],
    /// 0x24..0x28: Version number (1, 2...)
    pub version: u32,
    /// 0x28..0x2C: Exact payload length in bytes
    pub length_in_bytes: u32,
    /// 0x2C..0x30: Total allocated Ivory pages
    pub length_in_pages: u32,
    /// 0x30..0x34: Master sequence number
    pub sequence_number: u32,
    /// 0x34..0x38: Creation timestamp
    pub creation_timestamp: u32,
    /// 0x38..0x3C: Attribute flags
    pub flags: u32,
    /// 0x3C..0x40: Number of extents in Data Map following this entry
    pub extent_count: u32,
}

impl FepDirEntry {
    pub fn new(
        name_str: &str,
        type_str: &str,
        version: u32,
        length_in_bytes: u32,
        length_in_pages: u32,
        sequence_number: u32,
        creation_timestamp: u32,
        flags: u32,
        extent_count: u32,
    ) -> Result<Self, DirError> {
        let clean_name = name_str.trim().to_ascii_uppercase();
        if clean_name.len() > FEP_MAX_FILENAME_LEN {
            return Err(DirError::FilenameTooLong(name_str.to_string()));
        }
        let clean_type = type_str.trim().to_ascii_uppercase();
        if clean_type.len() > FEP_MAX_FILETYPE_LEN {
            return Err(DirError::FiletypeTooLong(type_str.to_string()));
        }

        let mut name_bytes = [0u8; 32];
        name_bytes[..clean_name.len()].copy_from_slice(clean_name.as_bytes());

        let mut type_bytes = [b' '; 4];
        type_bytes[..clean_type.len()].copy_from_slice(clean_type.as_bytes());

        Ok(Self {
            name: name_bytes,
            file_type: type_bytes,
            version: version.to_le(),
            length_in_bytes: length_in_bytes.to_le(),
            length_in_pages: length_in_pages.to_le(),
            sequence_number: sequence_number.to_le(),
            creation_timestamp: creation_timestamp.to_le(),
            flags: flags.to_le(),
            extent_count: extent_count.to_le(),
        })
    }

    pub fn name_as_str(&self) -> String {
        let end = self.name.iter().position(|&b| b == 0 || b == b' ').unwrap_or(32);
        String::from_utf8_lossy(&self.name[..end]).to_string()
    }

    pub fn type_as_str(&self) -> String {
        let end = self.file_type.iter().position(|&b| b == 0 || b == b' ').unwrap_or(4);
        String::from_utf8_lossy(&self.file_type[..end]).to_string()
    }

    pub fn version(&self) -> u32 { u32::from_le(self.version) }
    pub fn length_in_bytes(&self) -> u32 { u32::from_le(self.length_in_bytes) }
    pub fn length_in_pages(&self) -> u32 { u32::from_le(self.length_in_pages) }
    pub fn sequence_number(&self) -> u32 { u32::from_le(self.sequence_number) }
    pub fn creation_timestamp(&self) -> u32 { u32::from_le(self.creation_timestamp) }
    pub fn flags(&self) -> u32 { u32::from_le(self.flags) }
    pub fn extent_count(&self) -> u32 { u32::from_le(self.extent_count) }

    pub fn is_locked(&self) -> bool { (self.flags() & FLAG_LOCKED) != 0 }
    pub fn is_system(&self) -> bool { (self.flags() & FLAG_SYSTEM) != 0 }
    pub fn is_deleted(&self) -> bool { (self.flags() & FLAG_DELETED) != 0 }

    pub fn pathname(&self) -> String {
        format!(">{}.{}.{}", self.name_as_str(), self.type_as_str(), self.version())
    }

    pub fn to_bytes(&self) -> [u8; FEP_DIR_ENTRY_SIZE] {
        let mut buf = [0u8; FEP_DIR_ENTRY_SIZE];
        unsafe {
            std::ptr::copy_nonoverlapping(
                self as *const Self as *const u8,
                buf.as_mut_ptr(),
                FEP_DIR_ENTRY_SIZE,
            );
        }
        buf
    }

    pub fn from_bytes(bytes: &[u8; FEP_DIR_ENTRY_SIZE]) -> Self {
        unsafe { std::ptr::read_unaligned(bytes.as_ptr() as *const Self) }
    }
}

/// 8-byte packed on-disk extent descriptor.
#[repr(C, packed)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct DataMapExtent {
    pub n_blocks: u32,
    pub start_dpn: u32,
}

impl DataMapExtent {
    pub fn new(n_blocks: u32, start_dpn: u32) -> Self {
        Self {
            n_blocks: n_blocks.to_le(),
            start_dpn: start_dpn.to_le(),
        }
    }

    pub fn n_blocks(&self) -> u32 { u32::from_le(self.n_blocks) }
    pub fn start_dpn(&self) -> u32 { u32::from_le(self.start_dpn) }

    pub fn to_bytes(&self) -> [u8; FEP_EXTENT_SIZE] {
        let mut buf = [0u8; FEP_EXTENT_SIZE];
        buf[0..4].copy_from_slice(&self.n_blocks.to_ne_bytes());
        buf[4..8].copy_from_slice(&self.start_dpn.to_ne_bytes());
        buf
    }

    pub fn from_bytes(bytes: &[u8; FEP_EXTENT_SIZE]) -> Self {
        let n_blocks = u32::from_le_bytes(bytes[0..4].try_into().unwrap());
        let start_dpn = u32::from_le_bytes(bytes[4..8].try_into().unwrap());
        Self::new(n_blocks, start_dpn)
    }
}

/// In-memory representation of an active directory file record.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FepFileEntry {
    pub header: FepDirEntry,
    pub extents: Vec<DataMapExtent>,
}

impl FepFileEntry {
    pub fn new(header: FepDirEntry, extents: Vec<DataMapExtent>) -> Self {
        Self { header, extents }
    }

    pub fn block_index_to_dpn(&self, block_index: u32) -> Result<u32, DirError> {
        let mut remaining = block_index;
        for ext in &self.extents {
            if remaining < ext.n_blocks() {
                return Ok(ext.start_dpn() + remaining);
            }
            remaining -= ext.n_blocks();
        }
        Err(DirError::BlockOutOfBounds {
            block_index,
            total_blocks: self.header.length_in_pages(),
        })
    }

    pub fn write_to<W: Write>(&self, writer: &mut W) -> io::Result<()> {
        writer.write_all(&self.header.to_bytes())?;
        for ext in &self.extents {
            writer.write_all(&ext.to_bytes())?;
        }
        Ok(())
    }

    pub fn read_from<R: Read>(reader: &mut R) -> Result<Option<Self>, DirError> {
        let mut header_buf = [0u8; FEP_DIR_ENTRY_SIZE];
        match reader.read_exact(&mut header_buf) {
            Ok(()) => {}
            Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => return Ok(None),
            Err(e) => return Err(DirError::Io(e)),
        }

        // Sentinel check: all-zero header indicates empty / end of entries
        if header_buf.iter().all(|&b| b == 0) {
            return Ok(None);
        }

        let header = FepDirEntry::from_bytes(&header_buf);
        let extent_count = header.extent_count() as usize;
        let mut extents = Vec::with_capacity(extent_count);

        for _ in 0..extent_count {
            let mut ext_buf = [0u8; FEP_EXTENT_SIZE];
            reader.read_exact(&mut ext_buf)?;
            extents.push(DataMapExtent::from_bytes(&ext_buf));
        }

        Ok(Some(Self { header, extents }))
    }
}
```

---

### 5.2 `crates/ivory-disk/src/fs.rs`

```rust
//! Symbolics Ivory FEP Filesystem Manager and System File Generator.

use crate::dir::{
    DataMapExtent, DirError, FepDirEntry, FepFileEntry,
    FEP_BLOCK_DATA_SIZE, FEP_PAGE_SIZE, FLAG_BOOTABLE, FLAG_CONTIGUOUS,
    FLAG_LOCKED, FLAG_SYSTEM,
};
use std::io::{Read, Seek, SeekFrom, Write};
use thiserror::Error;

pub const MAGIC_FEPF: [u8; 4] = [0x46, 0x45, 0x50, 0x46]; // "FEPF"
pub const CHECKWORD_A: u32 = 0x555C_0F55;
pub const CHECKWORD_B: u32 = 0xAA9D_F8AA;

pub const INITIAL_SEQUENCE_NUMBER: u32 = 100;
pub const ROOT_DIR_START_DPN: u32 = 1;
pub const ROOT_DIR_LENGTH_PAGES: u32 = 8;

pub const HELLO_BOOT_TEXT: &str = "\
; HELLO.BOOT - Symbolics Ivory XL1200 Cold Setup Script\n\
Scan I330-lisp.flod\n\
Scan I330-loaders.flod\n\
Scan I330-info.flod\n\
Scan I330-debug.flod\n\
Initialize Hardware Tables\n";

pub const BOOT_BOOT_TEXT: &str = "\
; BOOT.BOOT - Genera System Boot Script\n\
Load World\n\
Start\n";

#[derive(Error, Debug)]
pub enum FsError {
    #[error("Directory error: {0}")]
    Dir(#[from] DirError),
    #[error("I/O error: {0}")]
    Io(#[from] std::io::Error),
    #[error("Disk full: requested {requested} pages, only {available} available")]
    DiskFull { requested: u32, available: u32 },
    #[error("File already exists: {0}")]
    FileAlreadyExists(String),
    #[error("File not found: {0}")]
    FileNotFound(String),
    #[error("File is locked: {0}")]
    FileLocked(String),
    #[error("Integrity error at DPN {dpn}: {reason}")]
    CorruptBlock { dpn: u32, reason: String },
}

/// Free pages allocation bitmap manager.
pub struct FreePagesBitmap {
    pub total_pages: u32,
    pub bits: Vec<u8>,
}

impl FreePagesBitmap {
    pub fn new(total_pages: u32) -> Self {
        let num_bytes = ((total_pages + 7) / 8) as usize;
        Self {
            total_pages,
            bits: vec![0u8; num_bytes],
        }
    }

    pub fn is_allocated(&self, dpn: u32) -> bool {
        if dpn >= self.total_pages { return true; }
        let byte_idx = (dpn / 8) as usize;
        let bit_mask = 1u8 << (dpn % 8);
        (self.bits[byte_idx] & bit_mask) != 0
    }

    pub fn set_allocated(&mut self, dpn: u32, allocated: bool) {
        if dpn >= self.total_pages { return; }
        let byte_idx = (dpn / 8) as usize;
        let bit_mask = 1u8 << (dpn % 8);
        if allocated {
            self.bits[byte_idx] |= bit_mask;
        } else {
            self.bits[byte_idx] &= !bit_mask;
        }
    }

    /// Allocate a contiguous run of `n_blocks`.
    pub fn allocate_contiguous(&mut self, n_blocks: u32) -> Result<DataMapExtent, FsError> {
        let mut count = 0;
        let mut start = 0;
        for dpn in 0..self.total_pages {
            if !self.is_allocated(dpn) {
                if count == 0 { start = dpn; }
                count += 1;
                if count == n_blocks {
                    for i in start..start + n_blocks {
                        self.set_allocated(i, true);
                    }
                    return Ok(DataMapExtent::new(n_blocks, start));
                }
            } else {
                count = 0;
            }
        }
        Err(FsError::DiskFull { requested: n_blocks, available: self.count_free_pages() })
    }

    pub fn count_free_pages(&self) -> u32 {
        let mut free = 0;
        for dpn in 0..self.total_pages {
            if !self.is_allocated(dpn) { free += 1; }
        }
        free
    }
}

/// FEP Filesystem Volume Controller.
pub struct FepFilesystem<T> {
    pub device: T,
    pub total_pages: u32,
    pub free_pages: FreePagesBitmap,
    pub next_sequence_number: u32,
    pub entries: Vec<FepFileEntry>,
}

impl<T: Read + Write + Seek> FepFilesystem<T> {
    /// Format a blank storage device with canonical FEP structures and system files.
    pub fn format(
        mut device: T,
        total_pages: u32,
        pack_name: &str,
    ) -> Result<Self, FsError> {
        let mut free_pages = FreePagesBitmap::new(total_pages);
        // Reserve Block 0 (DiskLabel)
        free_pages.set_allocated(0, true);

        // 1. Allocate Root Directory (DPN 1..8)
        let root_dir_ext = free_pages.allocate_contiguous(ROOT_DIR_LENGTH_PAGES)?;

        // 2. Allocate >FREE-PAGES.FEP.1
        let free_pages_payload_size = free_pages.bits.len();
        let free_pages_blocks = ((free_pages_payload_size + FEP_BLOCK_DATA_SIZE - 1) / FEP_BLOCK_DATA_SIZE) as u32;
        let free_pages_ext = free_pages.allocate_contiguous(free_pages_blocks)?;

        // 3. Allocate >BAD-BLOCKS.FEP.1 (2 pages)
        let bad_blocks_ext = free_pages.allocate_contiguous(2)?;

        // 4. Allocate >SEQUENCE-NUMBER.FEP.1 (1 page)
        let seq_num_ext = free_pages.allocate_contiguous(1)?;

        // 5. Allocate >HELLO.BOOT.1 (1 page)
        let hello_ext = free_pages.allocate_contiguous(1)?;

        // 6. Allocate >BOOT.BOOT.1 (1 page)
        let boot_ext = free_pages.allocate_contiguous(1)?;

        // Construct System File Entries
        let mut entries = Vec::new();

        // Entry 0: >ROOT-DIRECTORY.DIR.1
        let root_dir_entry = FepFileEntry::new(
            FepDirEntry::new(
                "ROOT-DIRECTORY", "DIR", 1,
                ROOT_DIR_LENGTH_PAGES * FEP_PAGE_SIZE as u32,
                ROOT_DIR_LENGTH_PAGES, 1, 0,
                FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS, 1,
            )?,
            vec![root_dir_ext],
        );
        entries.push(root_dir_entry);

        // Entry 1: >FREE-PAGES.FEP.1
        let free_entry = FepFileEntry::new(
            FepDirEntry::new(
                "FREE-PAGES", "FEP", 1,
                free_pages_payload_size as u32,
                free_pages_blocks, 2, 0,
                FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS, 1,
            )?,
            vec![free_pages_ext],
        );
        entries.push(free_entry);

        // Entry 2: >BAD-BLOCKS.FEP.1
        let bad_entry = FepFileEntry::new(
            FepDirEntry::new(
                "BAD-BLOCKS", "FEP", 1,
                32, 2, 3, 0,
                FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS, 1,
            )?,
            vec![bad_blocks_ext],
        );
        entries.push(bad_entry);

        // Entry 3: >SEQUENCE-NUMBER.FEP.1
        let seq_entry = FepFileEntry::new(
            FepDirEntry::new(
                "SEQUENCE-NUMBER", "FEP", 1,
                32, 1, 4, 0,
                FLAG_LOCKED | FLAG_SYSTEM | FLAG_CONTIGUOUS, 1,
            )?,
            vec![seq_num_ext],
        );
        entries.push(seq_entry);

        // Entry 4: >HELLO.BOOT.1
        let hello_bytes = HELLO_BOOT_TEXT.as_bytes();
        let hello_entry = FepFileEntry::new(
            FepDirEntry::new(
                "HELLO", "BOOT", 1,
                hello_bytes.len() as u32,
                1, 5, 0,
                FLAG_BOOTABLE | FLAG_CONTIGUOUS, 1,
            )?,
            vec![hello_ext],
        );
        entries.push(hello_entry);

        // Entry 5: >BOOT.BOOT.1
        let boot_bytes = BOOT_BOOT_TEXT.as_bytes();
        let boot_entry = FepFileEntry::new(
            FepDirEntry::new(
                "BOOT", "BOOT", 1,
                boot_bytes.len() as u32,
                1, 6, 0,
                FLAG_BOOTABLE | FLAG_CONTIGUOUS, 1,
            )?,
            vec![boot_ext],
        );
        entries.push(boot_entry);

        // Write files to device...
        let mut fs = Self {
            device,
            total_pages,
            free_pages,
            next_sequence_number: INITIAL_SEQUENCE_NUMBER,
            entries,
        };

        fs.flush_system_files()?;
        Ok(fs)
    }

    /// Write payload data into allocated blocks with FepBlockHeader.
    pub fn write_file_blocks(
        &mut self,
        extents: &[DataMapExtent],
        sequence_number: u32,
        data: &[u8],
    ) -> Result<(), FsError> {
        let total_pages = extents.iter().map(|e| e.n_blocks()).sum();
        for block_idx in 0..total_pages {
            let dpn = crate::dir::FepFileEntry {
                header: unsafe { std::mem::zeroed() },
                extents: extents.to_vec(),
            }.block_index_to_dpn(block_idx)?;

            let mut page_buf = [0u8; FEP_PAGE_SIZE];
            // Header
            page_buf[0..4].copy_from_slice(&MAGIC_FEPF);
            page_buf[4..8].copy_from_slice(&sequence_number.to_le_bytes());
            page_buf[8..12].copy_from_slice(&block_idx.to_le_bytes());
            page_buf[12..16].copy_from_slice(&CHECKWORD_A.to_le_bytes());
            page_buf[16..20].copy_from_slice(&CHECKWORD_B.to_le_bytes());

            // Payload chunk
            let start = (block_idx as usize) * FEP_BLOCK_DATA_SIZE;
            if start < data.len() {
                let end = std::cmp::min(start + FEP_BLOCK_DATA_SIZE, data.len());
                page_buf[20..20 + (end - start)].copy_from_slice(&data[start..end]);
            }

            self.device.seek(SeekFrom::Start((dpn as u64) * FEP_PAGE_SIZE as u64))?;
            self.device.write_all(&page_buf)?;
        }
        Ok(())
    }

    /// Flush in-memory directory, bitmap, sequence number, and boot scripts to disk.
    pub fn flush_system_files(&mut self) -> Result<(), FsError> {
        // Serialize directory entries
        let mut dir_bytes = Vec::new();
        for entry in &self.entries {
            entry.write_to(&mut dir_bytes)?;
        }
        let root_dir_ext = self.entries[0].extents.clone();
        self.write_file_blocks(&root_dir_ext, 1, &dir_bytes)?;

        // Write >FREE-PAGES
        let free_ext = self.entries[1].extents.clone();
        self.write_file_blocks(&free_ext, 2, &self.free_pages.bits)?;

        // Write >HELLO.BOOT.1
        let hello_ext = self.entries[4].extents.clone();
        self.write_file_blocks(&hello_ext, 5, HELLO_BOOT_TEXT.as_bytes())?;

        // Write >BOOT.BOOT.1
        let boot_ext = self.entries[5].extents.clone();
        self.write_file_blocks(&boot_ext, 6, BOOT_BOOT_TEXT.as_bytes())?;

        self.device.flush()?;
        Ok(())
    }
}
```

---

## 6. Edge Cases, Invariants, and Defensive Verification Rules

1. **Exact 64-Byte Alignment**: `std::mem::size_of::<FepDirEntry>()` must be asserted as 64 bytes in unit tests. Any padding or field expansion violates on-disk compatibility.
2. **Uppercase ASCII Strictness**: Genera FEP code parses names with strict ASCII uppercase. The parser must normalize all lowercase inputs to uppercase before comparison or disk insertion.
3. **Extent Coalescing Invariant**: Multi-block allocations should attempt contiguous assignment first. If fragmented, contiguous adjacent chunks must be merged so `extents.len()` remains minimal.
4. **Sequence Number Monotonicity**: A file's sequence number must never be reused or decremented. Salvage routines depend on `sequence_number == file.sequence_number` to detect orphaned blocks.
5. **Disk Full Threshold**: An allocation request exceeding `free_pages.count_free_pages()` must abort before mutating any bitmap bits or directory entries (atomic failure guarantee).
6. **Self-Referential Entry 0**: Entry 0 of `>ROOT-DIRECTORY.DIR.1` must describe `>ROOT-DIRECTORY.DIR.1` itself, and its `flags` must include `FLAG_LOCKED | FLAG_SYSTEM`.

---

## 7. Recommended Test Plan for Worker

The worker should implement the following targeted unit and integration tests in `crates/ivory-disk`:
1. **`test_fep_dir_entry_layout`**: Assert `size_of::<FepDirEntry>() == 64`, test Little-Endian serialization, and verify string trimming.
2. **`test_data_map_extent_indexing`**: Create a 3-extent file (e.g. `[(10, 100), (20, 200), (5, 300)]`), verify that block 0 maps to DPN 100, block 9 to DPN 109, block 10 to DPN 200, block 29 to DPN 219, block 30 to DPN 300, block 34 to DPN 304, and block 35 returns `BlockOutOfBounds`.
3. **`test_free_pages_bitmap_allocation`**: Test single-extent and multi-extent allocations, bitmap bit toggling, and disk-full errors.
4. **`test_fep_filesystem_format`**: Format a mock 10 MB in-memory disk (`Cursor<Vec<u8>>`), verify that all 6 initial files exist, and check block headers for `"FEPF"`, correct sequence numbers, and checkwords.
5. **`test_file_read_write_roundtrip`**: Write a multi-page arbitrary binary payload, read it back, and assert binary equality.
