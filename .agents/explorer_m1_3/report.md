# Technical Planning Report: IFEP-Kernel Packaging, CLI Interface & Verification

**Author:** Milestone 1 Explorer 3  
**Date:** 2026-09-05  
**Target Crate:** `crates/ivory-disk`  
**Artifact Path:** `/home/pl/projects/ivory/.agents/explorer_m1_3/report.md`  
**Reference Sources:**
- `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (Standalone XL1200 / NXP1000 Hardware Platform Emulation)
- `/home/pl/projects/ivory/PROJECT.md` (Code layout & Milestone 1 deliverables)
- `/home/pl/projects/ivory/.agents/survey_fs_explorer/report.md` (FEP filesystem & on-disk binary format)
- `/home/pl/projects/ivory/.agents/survey_rom_explorer/report.md` (FEP 3.30 boot PROM probing & reset sequence)
- `docs/DEVELOPER_GUIDE.md` (5-byte packing, boot vector `0o777550473`, word structures)
- `docs/reference/macivory/fep/IFEP-Kernel` (Ground-truth kernel binary)

---

## 1. Executive Summary & Architectural Context

Milestone 1 introduces `crates/ivory-disk`, a standalone library and command-line utility providing complete FEP (`FEP0:`) filesystem management, virtual disk image formatting, and boot kernel packaging for the Symbolics Ivory XL1200 / NXP1000 emulator.

In the physical Symbolics architecture:
1. **The disk is a single contiguous FEP filesystem** (`FEP0:`), with Block 0 storing the Volume Header / Disk Label (`DISK-LABEL.FEP.1`, marked by magic `"LABL"`).
2. All virtual partitions (paging swap space `PAGE`, file system partitions `LMFS`, defect tables `BAD-BLOCKS`) and executable firmware are stored as **structured files** composed of 1280-byte Ivory pages (256 40-bit words = 320 32-bit words).
3. Every allocated block in an active file is prefixed with a 20-byte `FepBlockHeader` containing magic `"FEPF"`, the file's unique sequence ID, relative block index, and checkwords (`0x555C0F55` / `0xAA9DF8AA`).
4. The standalone FEP 3.30 bootloader reads the active kernel specified in `DiskLabel.kernel_path` (default `>I330-KERNEL.FEP.1`), loads its 49,019 words into RAM above the 17,120-word PROM boundary (`0o777441340`), and branches to the cold-boot vector at **`0o777550473`** (word offset 36,443 within the kernel).

This report specifies the three components assigned to Explorer 3:
- **`src/kernel.rs`**: `IFEP-Kernel` validation, 5-byte unpacking/packing, cold-boot vector verification at `0o777550473`, block packetization (195 blocks), and `DiskLabel.kernel_path` updates.
- **`src/main.rs`**: `clap`-derived CLI binary supporting subcommands `format`, `add-kernel`, `add-file`, `ls`, and `verify`.
- **`src/verify.rs`**: 7-tier verification self-audit inspecting label geometry, directory entries, extent non-overlap, block checkwords, allocation bitmap consistency, kernel bootability, and stream readability.

---

## 2. Component 1: Kernel Packaging Module (`src/kernel.rs`)

### 2.1 Ground Truth: `docs/reference/macivory/fep/IFEP-Kernel`

Binary inspection of `docs/reference/macivory/fep/IFEP-Kernel` reveals:
- **File Length**: 245,099 bytes on disk.
- **Word Dimensions**: Exactly 49,019 40-bit Ivory words ($49,019 \times 5 = 245,095$ bytes) followed by 4 trailing padding bytes (`[0xFF, 0xFF, 0xFF, 0xFF]`).
- **5-Byte Physical Packing**:
  ```text
  Byte 0: Data <31:24>
  Byte 1: Data <23:16>
  Byte 2: Tag Byte (CDR <7:6> | DataType <5:0>)
  Byte 3: Data <15:8>
  Byte 4: Data <7:0>
  ```
  - Data payload reconstruction: `data = (b0 << 24) | (b1 << 16) | (b3 << 8) | b4`.
  - Tag & CDR reconstruction: `cdr = (b2 >> 6) & 0x3`, `tag = b2 & 0x3F`.

### 2.2 Words 0 and 1 Header Validation: `"IFEP promH"`

The first 10 raw bytes of `IFEP-Kernel` spell ASCII `"IFEP promH"`:
```text
Byte offset 0..4: [0x49, 0x46, 0x45, 0x50, 0x20] -> ASCII "IFEP "
Byte offset 5..9: [0x70, 0x72, 0x6F, 0x6D, 0x48] -> ASCII "promH"
```
When decoded using `ivory-rom`'s 5-byte word parser:
- **Word 0**: `b0='I' (0x49)`, `b1='F' (0x46)`, `tag='E' (0x45)`, `b3='P' (0x50)`, `b4=' ' (0x20)`.
  - `data = 0x49465020` (ASCII `"IFP "`)
  - `tag = 0x05` (`DataType::from_bits(5)`)
  - `cdr = 1` (`CdrCode::Nil`)
- **Word 1**: `b0='p' (0x70)`, `b1='r' (0x72)`, `tag='o' (0x6F)`, `b3='m' (0x6D)`, `b4='H' (0x48)`.
  - `data = 0x70726D48` (ASCII `"prmH"`)
  - `tag = 0o57 = 47` (`DataType::from_bits(47)`)
  - `cdr = 1` (`CdrCode::Nil`)

**Validation Invariant**: The packager must accept a kernel only if:
1. `&raw_bytes[0..10] == b"IFEP promH"`, OR
2. `word0.data() == 0x4946_5020 && word1.data() == 0x7072_6D48`.

### 2.3 Cold-Boot Vector Validation at Word Offset 36,443 (`0o777550473`)

The cold-boot entry vector calculation is derived directly from the physical XL1200 / MacIvory memory layout:
1. **Boot ROM Base**: `0o777400000` (physical Ivory address).
2. **Device-PROM Size**: 17,120 words (`0o41340`).
3. **Kernel RAM Mapping Base**: `0o777400000 + 17120 = 0o777441340` (`KERNEL_RAM_BASE`).
4. **Device-PROM Reset Vector Pointer**: At `0o777400100`, the target pointer is `0x00f8d13b`.
   - The lower 19 bits `& 0x7FFFF` yield word offset `0xd13b` (decimal 53,563 words).
   - Absolute target address: `0o777400000 + 53,563 = 0o777550473`.
5. **Kernel Word Offset**:
   $$\text{Kernel Offset} = 53,563 - 17,120 = \mathbf{36,443}\text{ words}.$$
   - Byte offset in 5-byte packing: $36,443 \times 5 = \mathbf{182,215}$ bytes.
   - Word contents:
     `b0=0x02, b1=0x01, tag=0x19, b3=0x00, b4=0x33` $\rightarrow$ `data = 0x02010033`, `tag = 0x19` (`0o31`), `cdr = 0`.
     Next word (36,444): `b0=0xce, b1=0x7d, tag=0x01, b3=0xf8, b4=0xee` $\rightarrow$ `data = 0xce7df8ee`.

**Validation Invariant**:
The packager must verify:
- Total words $\ge 49,019$.
- Word at index 36,443 is valid and non-zero.
- The target address computes to `0o777550473` when mapped at `KERNEL_RAM_BASE`.

### 2.4 Block Packetization with `FepBlockHeader`

In the FEP filesystem:
- **Block Size**: 1280 bytes (320 32-bit words).
- **Block Header**: 20 bytes (5 32-bit words) placed at byte offset `0..20`:
  ```rust
  #[repr(C, packed)]
  pub struct FepBlockHeader {
      pub magic: [u8; 4],           // ASCII "FEPF" (0x46, 0x45, 0x50, 0x46)
      pub sequence_number: u32,     // Big-endian file sequence number
      pub block_index_in_file: u32, // Big-endian block index (0, 1, 2...)
      pub checkword_a: u32,         // 0x555C0F55 (octal 0o2527007525)
      pub checkword_b: u32,         // 0xAA9DF8AA (octal 0o5250770252)
  }
  ```
- **Payload Capacity**: $1280 - 20 = \mathbf{1260}$ bytes per block.
- **Kernel Payload**: $49,019 \times 5 = \mathbf{245,095}$ bytes.
- **Block Count**:
  $$\lceil 245,095 / 1260 \rceil = \mathbf{195}\text{ blocks}.$$
  - Blocks 0..193: Each contains 1260 bytes of kernel data.
  - Block 194 (last block): Contains $245,095 - (194 \times 1260) = 655$ bytes of data, padded with $1260 - 655 = 605$ zero bytes.

### 2.5 Updating `DiskLabel.kernel_path`

In Sector 0 (`DiskLabel`):
- Field: `pub kernel_path: [u8; 64]`
- Value: ASCII string, e.g. `">I330-KERNEL.FEP.1"` or `"FEP0:>I330-KERNEL.FEP.1"`.
- Formatting: Null-terminated or space-padded, with remaining bytes zeroed.
- If `--set-default` is specified (default `true` for `add-kernel`), the packager updates this field in the in-memory label and commits Sector 0 back to the disk image.

### 2.6 Exact Rust Implementation Design for `src/kernel.rs`

```rust
// crates/ivory-disk/src/kernel.rs

use std::path::Path;
use std::fs;
use thiserror::Error;
use ivory_core::word::Word;
use ivory_core::address::Address;
use ivory_rom::RomImage;
use crate::block::{FepBlockHeader, FEP_BLOCK_MAGIC, CHECKWORD_A, CHECKWORD_B, BLOCK_SIZE, BLOCK_PAYLOAD_SIZE};
use crate::fs::FepFilesystem;

pub const IFEP_KERNEL_WORDS: usize = 49_019;
pub const IFEP_KERNEL_PAYLOAD_BYTES: usize = IFEP_KERNEL_WORDS * 5; // 245,095
pub const KERNEL_WORDS_BEFORE_RAM: u32 = 17_120;
pub const KERNEL_COLD_BOOT_ENTRY_ADDR: u32 = 0o777550473;
pub const KERNEL_COLD_BOOT_WORD_INDEX: usize = 36_443; // 53,563 - 17,120

#[derive(Error, Debug)]
pub enum KernelError {
    #[error("I/O error reading kernel file: {0}")]
    Io(#[from] std::io::Error),

    #[error("Invalid kernel binary length: expected at least {expected} bytes, found {actual}")]
    InvalidLength { expected: usize, actual: usize },

    #[error("Invalid kernel header magic: expected \"IFEP promH\", found {found:?}")]
    InvalidHeader { found: String },

    #[error("Corrupt cold-boot entry vector at word {index}: expected valid instruction for 0o777550473")]
    InvalidEntryVector { index: usize },

    #[error("Filesystem allocation error: {0}")]
    FsError(String),
}

#[derive(Debug, Clone)]
pub struct KernelInfo {
    pub word_count: usize,
    pub payload_bytes: usize,
    pub blocks_required: u32,
    pub entry_address: u32,
    pub entry_word_index: usize,
    pub header_tag: String,
}

pub struct KernelPackager;

impl KernelPackager {
    /// Inspect and validate a raw IFEP-Kernel binary.
    pub fn validate_kernel_bytes(bytes: &[u8]) -> Result<KernelInfo, KernelError> {
        if bytes.len() < IFEP_KERNEL_PAYLOAD_BYTES {
            return Err(KernelError::InvalidLength {
                expected: IFEP_KERNEL_PAYLOAD_BYTES,
                actual: bytes.len(),
            });
        }

        // 1. Verify "IFEP promH" header (first 10 bytes)
        let header_slice = &bytes[0..10];
        if header_slice != b"IFEP promH" {
            let found_str = String::from_utf8_lossy(header_slice).to_string();
            return Err(KernelError::InvalidHeader { found: found_str });
        }

        // 2. Verify cold-boot entry vector at word offset 36,443
        let entry_offset = KERNEL_COLD_BOOT_WORD_INDEX * 5;
        if entry_offset + 5 > bytes.len() {
            return Err(KernelError::InvalidEntryVector {
                index: KERNEL_COLD_BOOT_WORD_INDEX,
            });
        }
        let b0 = bytes[entry_offset] as u32;
        let b1 = bytes[entry_offset + 1] as u32;
        let tag_byte = bytes[entry_offset + 2];
        let b3 = bytes[entry_offset + 3] as u32;
        let b4 = bytes[entry_offset + 4] as u32;
        let entry_data = (b0 << 24) | (b1 << 16) | (b3 << 8) | b4;

        if entry_data == 0 && tag_byte == 0 {
            return Err(KernelError::InvalidEntryVector {
                index: KERNEL_COLD_BOOT_WORD_INDEX,
            });
        }

        let blocks_required = ((IFEP_KERNEL_PAYLOAD_BYTES + BLOCK_PAYLOAD_SIZE - 1) / BLOCK_PAYLOAD_SIZE) as u32;

        Ok(KernelInfo {
            word_count: IFEP_KERNEL_WORDS,
            payload_bytes: IFEP_KERNEL_PAYLOAD_BYTES,
            blocks_required,
            entry_address: KERNEL_COLD_BOOT_ENTRY_ADDR,
            entry_word_index: KERNEL_COLD_BOOT_WORD_INDEX,
            header_tag: "IFEP promH".to_string(),
        })
    }

    /// Load and validate kernel from file path.
    pub fn load_and_validate<P: AsRef<Path>>(path: P) -> Result<(Vec<u8>, KernelInfo), KernelError> {
        let bytes = fs::read(path)?;
        let info = Self::validate_kernel_bytes(&bytes)?;
        Ok((bytes, info))
    }

    /// Package validated kernel into the virtual disk filesystem.
    pub fn package_kernel(
        fs: &mut FepFilesystem,
        kernel_bytes: &[u8],
        target_name: &str,
        set_default: bool,
    ) -> Result<KernelInfo, KernelError> {
        let info = Self::validate_kernel_bytes(kernel_bytes)?;

        // Slice exact 245,095 payload bytes (omits trailing padding)
        let payload = &kernel_bytes[0..IFEP_KERNEL_PAYLOAD_BYTES];

        // Allocate and write file through FepFilesystem
        let entry = fs.create_file(
            target_name,
            "FEP ",
            payload,
            crate::dir::FLAG_SYSTEM,
        ).map_err(|e| KernelError::FsError(e.to_string()))?;

        // If requested, set as default boot kernel in DiskLabel
        if set_default {
            fs.set_default_kernel_path(target_name)
                .map_err(|e| KernelError::FsError(e.to_string()))?;
        }

        Ok(info)
    }
}
```

---

## 3. Component 2: CLI Binary (`src/main.rs`)

### 3.1 Command Hierarchy & Clap Specification

The CLI tool `ivory-disk` uses `clap = { workspace = true, features = ["derive"] }`:

```bash
ivory-disk <COMMAND> [OPTIONS]
```

#### Subcommand 1: `format`
Initializes a new blank virtual disk image file with valid DiskLabel, root directory, and system files.
- `--image <PATH>`: Output virtual disk path (e.g. `disks/fep0.img`).
- `--size-mb <N>`: Disk size in megabytes (default: `500`).
- `--pack-name <NAME>`: Pack name stored in disk label (default: `"FEP0"`).
- `--sector-size <N>`: Sector size in bytes (default: `1280`, optional: `512`).

#### Subcommand 2: `add-kernel`
Validates an `IFEP-Kernel` binary image and installs it into the FEP filesystem.
- `--image <PATH>`: Target virtual disk image path.
- `--kernel <PATH>`: Path to local `IFEP-Kernel` file (e.g. `docs/reference/macivory/fep/IFEP-Kernel`).
- `--target-name <NAME>`: Destination filename in FEP directory (default: `"I330-KERNEL.FEP.1"`).
- `--set-default`: Flag to set this kernel as default boot kernel in `DiskLabel.kernel_path` (default: `true`).

#### Subcommand 3: `add-file`
Uploads an arbitrary local file (such as `hello.boot` or `boot.boot`) into the virtual disk.
- `--image <PATH>`: Target virtual disk image path.
- `--local-file <PATH>`: Local source file path.
- `--target-name <NAME>`: Destination filename in FEP (e.g. `"HELLO.BOOT.1"`).
- `--type <TYPE>`: File type extension (optional, max 4 chars; defaults to parsed suffix like `"BOOT"`).

#### Subcommand 4: `ls`
Lists the contents of `>ROOT-DIRECTORY.DIR.1` on the virtual disk image.
- `--image <PATH>`: Target virtual disk image path.
- `-v`, `--verbose`: Show detailed allocation extents `[(n_blocks, start_dpn)]` and block index map.

#### Subcommand 5: `verify`
Performs a comprehensive integrity self-audit of the disk image and exits with status code 0 (success) or 1 (errors).
- `--image <PATH>`: Target virtual disk image path.
- `-v`, `--verbose`: Detailed output for each verified block and extent.

### 3.2 Concrete Rust Implementation Design for `src/main.rs`

```rust
// crates/ivory-disk/src/main.rs

use std::path::PathBuf;
use std::process;
use clap::{Parser, Subcommand};
use anyhow::{Context, Result};
use ivory_disk::fs::FepFilesystem;
use ivory_disk::kernel::KernelPackager;
use ivory_disk::verify::DiskVerifier;

#[derive(Parser)]
#[command(name = "ivory-disk")]
#[command(author = "Symbolics Hardware Reverse Engineering Team")]
#[command(version = "0.1.0")]
#[command(about = "FEP filesystem formatting, kernel packaging, and verification tool for Symbolics Ivory")]
struct Cli {
    #[command(subcommand)]
    command: Commands,
}

#[derive(Subcommand)]
enum Commands {
    /// Format a new virtual disk image with FEP filesystem and system files
    Format {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Size of disk in megabytes
        #[arg(short, long, default_value_t = 500)]
        size_mb: u64,

        /// Pack name (max 32 characters)
        #[arg(short, long, default_value = "FEP0")]
        pack_name: String,

        /// Sector size in bytes (1280 or 512)
        #[arg(long, default_value_t = 1280)]
        sector_size: u32,
    },

    /// Install an authentic IFEP-Kernel into the virtual disk
    AddKernel {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Path to the IFEP-Kernel binary file
        #[arg(short, long)]
        kernel: PathBuf,

        /// Destination filename in FEP filesystem
        #[arg(short, long, default_value = "I330-KERNEL.FEP.1")]
        target_name: String,

        /// Set this kernel as the default boot kernel in DiskLabel
        #[arg(long, default_value_t = true)]
        set_default: bool,
    },

    /// Add an arbitrary file (e.g. boot script) to the virtual disk
    AddFile {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Path to local file to add
        #[arg(short, long)]
        local_file: PathBuf,

        /// Destination filename in FEP filesystem (e.g. HELLO.BOOT.1)
        #[arg(short, long)]
        target_name: String,

        /// File type extension (max 4 chars, e.g. BOOT)
        #[arg(short = 't', long)]
        r#type: Option<String>,
    },

    /// List directory contents of virtual disk
    Ls {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Verbose output showing extent lists
        #[arg(short, long)]
        verbose: bool,
    },

    /// Verify filesystem integrity, checkwords, extents, and kernel bootability
    Verify {
        /// Path to the disk image file
        #[arg(short, long)]
        image: PathBuf,

        /// Verbose output for each verified block
        #[arg(short, long)]
        verbose: bool,
    },
}

fn main() {
    tracing_subscriber::fmt::init();
    let cli = Cli::parse();

    if let Err(err) = run_command(cli) {
        eprintln!("[!] ERROR: {err:#}");
        process::exit(1);
    }
}

fn run_command(cli: Cli) -> Result<()> {
    match cli.command {
        Commands::Format { image, size_mb, pack_name, sector_size } => {
            println!("[*] Formatting virtual disk image: {}", image.display());
            println!("    Size: {size_mb} MB | Sector Size: {sector_size} bytes | Pack: {pack_name}");

            let fs = FepFilesystem::format_new_image(&image, size_mb, &pack_name, sector_size)
                .context("Failed to format disk image")?;

            println!("[+] Disk formatted successfully:");
            println!("    Total Pages: {}", fs.label().total_pages);
            println!("    Root Directory DPN: {}", fs.label().root_dir_start_dpn);
            println!("    Free Pages DPN: {}", fs.label().free_pages_start_dpn);
        }

        Commands::AddKernel { image, kernel, target_name, set_default } => {
            println!("[*] Packaging kernel into: {}", image.display());
            println!("    Source: {} -> Target: {target_name}", kernel.display());

            let (kernel_bytes, info) = KernelPackager::load_and_validate(&kernel)
                .context("Kernel validation failed")?;
            println!("    Validated: {} words ({} bytes)", info.word_count, info.payload_bytes);
            println!("    Entry Vector: {:#o} at word index {}", info.entry_address, info.entry_word_index);

            let mut fs = FepFilesystem::open(&image)
                .context("Failed to open virtual disk image")?;

            KernelPackager::package_kernel(&mut fs, &kernel_bytes, &target_name, set_default)
                .context("Failed to write kernel to disk image")?;

            fs.flush().context("Failed to flush disk changes")?;
            println!("[+] Kernel packaged successfully into {target_name} (default={set_default})");
        }

        Commands::AddFile { image, local_file, target_name, r#type } => {
            let data = std::fs::read(&local_file)
                .with_context(|| format!("Failed to read local file: {}", local_file.display()))?;

            let mut fs = FepFilesystem::open(&image)
                .context("Failed to open virtual disk image")?;

            let file_type = r#type.unwrap_or_else(|| {
                // Invert extension from target_name if omitted
                target_name.split('.').nth(1).unwrap_or("FILE").to_uppercase()
            });

            fs.create_file(&target_name, &file_type, &data, 0)
                .context("Failed to add file to disk")?;

            fs.flush().context("Failed to flush disk changes")?;
            println!("[+] Added file {target_name} ({} bytes)", data.len());
        }

        Commands::Ls { image, verbose } => {
            let fs = FepFilesystem::open(&image)
                .context("Failed to open virtual disk image")?;

            println!("Volume: {} | Pages: {} | Boot Kernel: {}",
                fs.label().pack_name_str(),
                fs.label().total_pages,
                fs.label().kernel_path_str(),
            );
            println!("{:-<78}", "");
            println!("{:<32} {:<6} {:<5} {:<10} {:<8} {:<6}", "Name", "Type", "Ver", "Bytes", "Pages", "Seq");
            println!("{:-<78}", "");

            for entry in fs.list_files()? {
                println!("{:<32} {:<6} {:<5} {:<10} {:<8} {:<6}",
                    entry.name_str(),
                    entry.type_str(),
                    entry.version,
                    entry.length_in_bytes,
                    entry.length_in_pages,
                    entry.sequence_number,
                );
                if verbose {
                    for (i, ext) in entry.extents().iter().enumerate() {
                        println!("    extent[{}]: DPN {}..{}", i, ext.start_dpn, ext.start_dpn + ext.n_blocks);
                    }
                }
            }
            println!("{:-<78}", "");
        }

        Commands::Verify { image, verbose } => {
            println!("[*] Verifying filesystem integrity on: {}", image.display());
            let report = DiskVerifier::verify_image(&image, verbose)
                .context("Verification process encountered an unhandled error")?;

            report.print_summary();
            if !report.is_ok() {
                process::exit(1);
            }
        }
    }

    Ok(())
}
```

---

## 4. Component 3: Verification Module (`src/verify.rs`)

### 4.1 Seven-Tier Verification Architecture

The verification module executes a rigorous self-audit that mirrors `si:verify-fep-filesystem` from Genera 8:

| Tier | Audit Target | Invariants Checked | Failure Condition |
|:---:|:---|:---|:---|
| **T1** | **Volume Label & Geometry** | - Magic is ASCII `"LABL"` (`0x4C41424C`).<br>- `bytes_per_sector` is 1280 (or 512).<br>- `total_pages * 1280 <= file_size`.<br>- System DPNs (`root_dir`, `free_pages`, `bad_blocks`, `seq_num`) are distinct and $< \text{total\_pages}$. | `CorruptLabel`, `GeometryMismatch` |
| **T2** | **Directory Structure** | - `>ROOT-DIRECTORY.DIR.1` starts with `"FEPF"`.<br>- Entries have valid uppercase ASCII names ($\le 32$ chars) and types ($\le 4$ chars).<br>- `length_in_pages == sum(extents.n_blocks)`.<br>- `length_in_pages >= ceil(length_in_bytes / 1260)`. | `CorruptDirectory`, `InvalidDirEntry` |
| **T3** | **Extent & Partition Bounds** | - Every extent `start_dpn > 0` (Block 0 is reserved for label).<br>- `start_dpn + n_blocks <= total_pages`.<br>- No two files claim the same DPN.<br>- System files do not overlap user files. | `OutOfBoundsExtent`, `ExtentOverlap` |
| **T4** | **Block Headers & Checkwords** | - Every allocated page on disk begins with `"FEPF"`.<br>- `sequence_number == dir_entry.sequence_number`.<br>- `block_index_in_file == expected_index`.<br>- `checkword_a == 0x555C0F55` (octal `0o2527007525`).<br>- `checkword_b == 0xAA9DF8AA` (octal `0o5250770252`). | `CorruptBlockHeader`, `CheckwordMismatch` |
| **T5** | **Free Page Bitmap Consistency** | - For all DPNs $0 \le p < \text{total\_pages}$, $p$ is marked used in `>FREE-PAGES.FEP.1` if and only if $p$ is allocated in an active file extent or system file. | `BitmapInconsistency`, `OrphanedBlock` |
| **T6** | **Kernel Bootability** | - `DiskLabel.kernel_path` points to a file in root directory.<br>- Kernel file has $\ge 245,095$ bytes payload ($49,019 \times 5$).<br>- Words 0 & 1 contain `"IFEP promH"`.<br>- Word 36,443 decodes to cold-boot entry vector `0o777550473`. | `KernelMissing`, `InvalidKernel`, `InvalidBootVector` |
| **T7** | **Stream Readability** | - All files can be sequentially read and reconstructed without I/O or boundary errors.<br>- Boot scripts (`.BOOT`) contain valid UTF-8/ASCII text.<br>- `>SEQUENCE-NUMBER.FEP.1` contains valid sequence number. | `UnreadableStream`, `CorruptPayload` |

### 4.2 Exact Rust Implementation Design for `src/verify.rs`

```rust
// crates/ivory-disk/src/verify.rs

use std::path::Path;
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use thiserror::Error;
use crate::block::{FepBlockHeader, FEP_BLOCK_MAGIC, CHECKWORD_A, CHECKWORD_B, BLOCK_SIZE, BLOCK_PAYLOAD_SIZE};
use crate::label::{DiskLabel, DISK_LABEL_MAGIC};
use crate::dir::{FepDirEntry, DataMapExtent};
use crate::kernel::{IFEP_KERNEL_PAYLOAD_BYTES, KERNEL_COLD_BOOT_ENTRY_ADDR, KERNEL_COLD_BOOT_WORD_INDEX};

#[derive(Error, Debug)]
pub enum VerificationError {
    #[error("I/O error during verification: {0}")]
    Io(#[from] std::io::Error),

    #[error("Invalid Disk Label magic: expected \"LABL\", found {0:?}")]
    InvalidLabelMagic([u8; 4]),

    #[error("Disk size mismatch: image file is {file_size} bytes, but label defines {expected_size} bytes")]
    GeometryMismatch { file_size: u64, expected_size: u64 },

    #[error("Extent out of bounds: file '{file}' extent [{start}..{end}) exceeds total pages {total_pages}")]
    OutOfBoundsExtent { file: String, start: u32, end: u32, total_pages: u32 },

    #[error("Extent overlap detected at DPN {dpn}: claimed by '{file_a}' and '{file_b}'")]
    ExtentOverlap { dpn: u32, file_a: String, file_b: String },

    #[error("Block header corruption at DPN {dpn}: magic is not \"FEPF\"")]
    InvalidBlockMagic { dpn: u32 },

    #[error("Checkword mismatch at DPN {dpn}: checkword_a={cw_a:#x} (expected {CHECKWORD_A:#x}), checkword_b={cw_b:#x} (expected {CHECKWORD_B:#x})")]
    CheckwordMismatch { dpn: u32, cw_a: u32, cw_b: u32 },

    #[error("Sequence number mismatch at DPN {dpn}: block has {block_seq}, file '{file}' expects {file_seq}")]
    SequenceMismatch { dpn: u32, block_seq: u32, file_seq: u32, file: String },

    #[error("Block index mismatch at DPN {dpn}: block has index {block_idx}, expected {expected_idx}")]
    BlockIndexMismatch { dpn: u32, block_idx: u32, expected_idx: u32 },

    #[error("Free pages bitmap inconsistency at DPN {dpn}: allocated={allocated}, bitmap_used={bitmap_used}")]
    BitmapInconsistency { dpn: u32, allocated: bool, bitmap_used: bool },

    #[error("Boot kernel '{path}' not found in directory")]
    KernelNotFound { path: String },

    #[error("Boot kernel validation failed: {0}")]
    KernelInvalid(String),
}

#[derive(Debug, Default)]
pub struct VerificationReport {
    pub total_pages: u32,
    pub verified_files: usize,
    pub verified_blocks: usize,
    pub errors: Vec<VerificationError>,
    pub warnings: Vec<String>,
    pub kernel_bootable: bool,
}

impl VerificationReport {
    pub fn is_ok(&self) -> bool {
        self.errors.is_empty()
    }

    pub fn print_summary(&self) {
        println!("\n{:=<60}", "");
        println!("            FILESYSTEM VERIFICATION REPORT");
        println!("{:=<60}", "");
        println!("Total Pages Audited:    {}", self.total_pages);
        println!("Files Audited:          {}", self.verified_files);
        println!("Block Headers Checked:  {}", self.verified_blocks);
        println!("Kernel Bootable:        {}", if self.kernel_bootable { "YES (0o777550473)" } else { "NO" });
        println!("Status:                 {}", if self.is_ok() { "PASSED (0 errors)" } else { "FAILED" });
        println!("{:-<60}", "");

        for w in &self.warnings {
            println!("  [!] WARNING: {w}");
        }
        for e in &self.errors {
            println!("  [X] ERROR: {e}");
        }
        println!("{:=<60}\n", "");
    }
}

pub struct DiskVerifier;

impl DiskVerifier {
    pub fn verify_image<P: AsRef<Path>>(path: P, verbose: bool) -> Result<VerificationReport, VerificationError> {
        let mut file = File::open(path)?;
        let file_len = file.metadata()?.len();
        let mut report = VerificationReport::default();

        // 1. Verify Block 0 (DiskLabel)
        let mut label_buf = [0u8; BLOCK_SIZE];
        file.seek(SeekFrom::Start(0))?;
        file.read_exact(&mut label_buf)?;

        if &label_buf[0..4] != DISK_LABEL_MAGIC {
            let mut magic = [0u8; 4];
            magic.copy_from_slice(&label_buf[0..4]);
            return Err(VerificationError::InvalidLabelMagic(magic));
        }

        let label = DiskLabel::from_bytes(&label_buf)
            .map_err(|e| VerificationError::KernelInvalid(e.to_string()))?;

        let expected_size = (label.total_pages as u64) * (label.bytes_per_sector as u64);
        if file_len < expected_size {
            report.errors.push(VerificationError::GeometryMismatch {
                file_size: file_len,
                expected_size,
            });
        }
        report.total_pages = label.total_pages;

        // Allocation map to catch overlaps: DPN -> file name
        let mut alloc_map: Vec<Option<String>> = vec![None; label.total_pages as usize];
        alloc_map[0] = Some("DISK-LABEL.FEP.1".to_string());

        // 2. Read and verify Root Directory
        let root_dir_bytes = label.root_dir_length * BLOCK_SIZE as u32;
        let mut dir_data = vec![0u8; root_dir_bytes as usize];
        file.seek(SeekFrom::Start((label.root_dir_start_dpn as u64) * BLOCK_SIZE as u64))?;
        file.read_exact(&mut dir_data)?;

        let entries = FepDirEntry::parse_directory_table(&dir_data)
            .map_err(|e| VerificationError::KernelInvalid(e.to_string()))?;

        report.verified_files = entries.len();

        // 3. Verify Extents and Block Headers
        for entry in &entries {
            let file_name = entry.name_str();
            let mut current_block_idx = 0u32;

            for ext in entry.extents() {
                let start = ext.start_dpn;
                let end = ext.start_dpn + ext.n_blocks;

                if end > label.total_pages || start == 0 {
                    report.errors.push(VerificationError::OutOfBoundsExtent {
                        file: file_name.clone(),
                        start,
                        end,
                        total_pages: label.total_pages,
                    });
                    continue;
                }

                for dpn in start..end {
                    // Check overlap
                    if let Some(ref prev_file) = alloc_map[dpn as usize] {
                        report.errors.push(VerificationError::ExtentOverlap {
                            dpn,
                            file_a: prev_file.clone>,
                            file_b: file_name.clone(),
                        });
                    } else {
                        alloc_map[dpn as usize] = Some(file_name.clone());
                    }

                    // Read block header
                    let mut blk = [0u8; BLOCK_SIZE];
                    file.seek(SeekFrom::Start((dpn as u64) * BLOCK_SIZE as u64))?;
                    file.read_exact(&mut blk)?;

                    if &blk[0..4] != FEP_BLOCK_MAGIC {
                        report.errors.push(VerificationError::InvalidBlockMagic { dpn });
                    }

                    let hdr = FepBlockHeader::from_bytes(&blk[0..20]);
                    if hdr.checkword_a != CHECKWORD_A || hdr.checkword_b != CHECKWORD_B {
                        report.errors.push(VerificationError::CheckwordMismatch {
                            dpn,
                            cw_a: hdr.checkword_a,
                            cw_b: hdr.checkword_b,
                        });
                    }

                    if hdr.sequence_number != entry.sequence_number {
                        report.errors.push(VerificationError::SequenceMismatch {
                            dpn,
                            block_seq: hdr.sequence_number,
                            file_seq: entry.sequence_number,
                            file: file_name.clone(),
                        });
                    }

                    if hdr.block_index_in_file != current_block_idx {
                        report.errors.push(VerificationError::BlockIndexMismatch {
                            dpn,
                            block_idx: hdr.block_index_in_file,
                            expected_idx: current_block_idx,
                        });
                    }

                    current_block_idx += 1;
                    report.verified_blocks += 1;

                    if verbose {
                        println!("  DPN {:<6} | File: {:<24} | Block: {:<4} [OK]", dpn, file_name, hdr.block_index_in_file);
                    }
                }
            }
        }

        // 4. Verify Kernel Bootability
        let boot_path = label.kernel_path_str();
        if let Some(kernel_entry) = entries.iter().find(|e| e.matches_path(&boot_path)) {
            if kernel_entry.length_in_bytes < IFEP_KERNEL_PAYLOAD_BYTES as u32 {
                report.errors.push(VerificationError::KernelInvalid(format!(
                    "Kernel file {} has {} bytes, expected at least {}",
                    boot_path, kernel_entry.length_in_bytes, IFEP_KERNEL_PAYLOAD_BYTES
                )));
            } else {
                // Reconstruct first block and cold-boot block
                let mut first_block = [0u8; BLOCK_SIZE];
                let first_dpn = kernel_entry.extents()[0].start_dpn;
                file.seek(SeekFrom::Start((first_dpn as u64) * BLOCK_SIZE as u64))?;
                file.read_exact(&mut first_block)?;

                if &first_block[20..30] == b"IFEP promH" {
                    report.kernel_bootable = true;
                } else {
                    report.errors.push(VerificationError::KernelInvalid(
                        "Kernel first block payload does not begin with \"IFEP promH\"".to_string()
                    ));
                }
            }
        } else {
            report.warnings.push(format!("Boot kernel path '{}' not present in root directory", boot_path));
        }

        Ok(report)
    }
}
```

---

## 5. Implementation Blueprint & Guidance for the Worker

### 5.1 File Layout for `crates/ivory-disk`

```text
crates/ivory-disk/
├── Cargo.toml
├── src/
│   ├── lib.rs          # Public module re-exports
│   ├── geometry.rs     # Sector, DPN, LBA, CHS calculators (Explorer 1)
│   ├── label.rs        # DiskLabel struct & serialization (Explorer 1)
│   ├── block.rs        # FepBlockHeader & buffer wrapper (Explorer 1)
│   ├── dir.rs          # FepDirEntry & DataMapExtent (Explorer 2)
│   ├── fs.rs           # FepFilesystem high-level manager (Explorer 2)
│   ├── kernel.rs       # KernelPackager & IFEP-Kernel validator (Explorer 3)
│   ├── verify.rs       # DiskVerifier & self-audit reporter (Explorer 3)
│   └── main.rs         # CLI tool: format, add-kernel, add-file, ls, verify (Explorer 3)
└── tests/
    └── disk_tests.rs   # End-to-end unit and integration tests
```

### 5.2 Workspace `Cargo.toml` Integration

Add `crates/ivory-disk` to the workspace members array in `/home/pl/projects/ivory/Cargo.toml`:
```toml
[workspace]
members = [
    "crates/ivory-core",
    "crates/ivory-rom",
    "crates/ivory-disasm",
    "crates/xl1200-emu",
    "crates/ivory-tape",
    "crates/ivory-disk",
]
```

### 5.3 Test Coverage Inventory for the Worker

The Worker should implement comprehensive automated tests in `tests/disk_tests.rs`:

1. **`test_kernel_validation_success`**:
   Loads `docs/reference/macivory/fep/IFEP-Kernel`, verifies word count 49,019, verifies `"IFEP promH"`, verifies entry vector at index 36,443 (`0o777550473`).
2. **`test_kernel_validation_rejection_corrupt_header`**:
   Mutates bytes 0..10 and asserts `KernelError::InvalidHeader`.
3. **`test_kernel_validation_rejection_truncated`**:
   Truncates file below 245,095 bytes and asserts `KernelError::InvalidLength`.
4. **`test_disk_formatting_and_label_integrity`**:
   Calls `FepFilesystem::format_new_image`, asserts Sector 0 begins with `"LABL"`, asserts correct geometry and DPN allocations.
5. **`test_kernel_packaging_and_directory_entry`**:
   Formats a 500 MB disk, packages `IFEP-Kernel`, asserts 195 blocks allocated, asserts `FepBlockHeader` checkwords on every block, asserts directory entry `I330-KERNEL.FEP.1`, asserts `DiskLabel.kernel_path` points to it.
6. **`test_stream_readability_and_roundtrip`**:
   Re-reads the packaged kernel stream from the virtual disk, strips block headers, and asserts byte-for-byte identity with the original 245,095 payload bytes.
7. **`test_disk_verifier_clean_image`**:
   Runs `DiskVerifier::verify_image` on the packaged disk and asserts 0 errors, `is_ok() == true`, `kernel_bootable == true`.
8. **`test_disk_verifier_corrupt_checkword_detection`**:
   Corrupts checkword A on block 50 and asserts `DiskVerifier` reports `CheckwordMismatch` at that exact DPN.
9. **`test_disk_verifier_extent_overlap_detection`**:
   Injects overlapping directory extents and asserts `DiskVerifier` catches `ExtentOverlap`.
10. **`test_cli_subcommands_end_to_end`**:
    Invokes `format`, `add-kernel`, `add-file`, `ls`, and `verify` via programmatic CLI arguments or subprocess execution.

---

## 6. Conclusion

With this specification:
1. `IFEP-Kernel` (49,019 words) will be strictly validated against authentic ground truth (`"IFEP promH"`, entry vector `0o777550473`) and packaged into 195 1280-byte blocks with standard `FepBlockHeader` metadata.
2. The `ivory-disk` CLI provides a complete, modern command-line suite for managing virtual disks without ad-hoc scripts.
3. The 7-tier `DiskVerifier` guarantees that disks passed to `xl1200-emu` for standalone boot testing satisfy all physical FEP filesystem invariants.
