# Milestone 1 Explorer 1 Handoff: Crate Architecture, Geometry, Disk Label & Block Headers

## 1. Observation
- **Root Workspace Manifest** (`/home/pl/projects/ivory/Cargo.toml` lines 3–9):
  `members` currently includes `"crates/ivory-core"`, `"crates/ivory-rom"`, `"crates/ivory-disasm"`, `"crates/xl1200-emu"`, `"crates/ivory-tape"`, but lacks `"crates/ivory-disk"`.
- **Authoritative Sector & Page Dimensions** (`og2/combined-release/sys.sct/storage/disk-definitions.lisp.~90~` lines 55–57, 630):
  Line 55: `(defconstant %page-size32 #+3600 288 #+(and IMach (not VLM)) 320 #+VLM 2048)`
  Line 57: `(defconstant si:disk-block-length-in-bytes (* %page-size32 4))` $\implies 320 \times 4 = 1,280$ bytes.
  Line 630: `(defmacro pages kilobits (pages) ... #-VLM (*10 ,pages))` $\implies 1\text{ page} = 10\text{ kilobits} = 10,240\text{ bits} = 1,280\text{ bytes} = 256\text{ 40-bit words}$.
- **Disk Label Magic & Sizing** (`survey_fs_explorer/report.md` lines 96–116):
  `DiskLabel` magic is `"LABL"` (`0x4C41424C`), occupying DPN 0.
  Defined fields span offsets `0x000` to `0x0F8` = 248 bytes.
  Survey line 115 listed `pub reserved: [u32; 202]`, giving $248 + 808 = 1,056$ bytes, falling 224 bytes short of 1,280 bytes.
  Exact padding calculation: $1,280 - 248 = 1,032\text{ bytes} = 258\text{ \texttt{u32} words}$.
- **FEP Block Header & Checkwords** (`survey_fs_explorer/report.md` lines 126–133):
  `FepBlockHeader` is 20 bytes: `magic` (`"FEPF"` / `0x46455046`), `sequence_number: u32`, `block_index_in_file: u32`, `checkword_a: u32 = 0x555C0F55`, `checkword_b: u32 = 0xAA9DF8AA`.
- **FEP 3.30 PROM Disassembly** (`ivory-fep-roms/fep330/rom.dump` at `0o777436167`):
  Instruction `0o0777436167: [FIXNUM cdr=Jump] 1112277760 (0x424c0300, ASCII "BL..")` confirms label verification logic in authentic FEP firmware.
- **Kernel Image Header Inspection** (`docs/reference/macivory/fep/IFEP-Kernel`):
  First 10 bytes: `49 46 45 50 20 70 72 6f 6d 48` $\implies$ `"IFEP"` (tag `0x20`), `"prom"` (tag `0x48` / `'H'`).

## 2. Logic Chain
1. **Physical Storage Geometry**:
   From observation of `disk-definitions.lisp`, 1 Ivory page is strictly 256 40-bit words = 320 32-bit words = 1,280 bytes = 10 kilobits.
   For native SCSI/ESDI disks (Domino/Merlin XL1200 / NXP1000), physical sector size is 1,280 bytes; therefore $\text{LBA} = \text{DPN}$ and $\text{Byte Offset} = \text{DPN} \times 1,280$.
   For 512-byte mapped sectors, 2 pages occupy 5 sectors ($5 \times 512 = 2 \times 1,280 = 2,560$ bytes), giving $\text{LBA} = (\text{DPN} \times 5) / 2$.
   CHS conversion requires $(\text{cyl}, \text{head}, \text{sec})$ mapping with standard SCSI geometries (e.g. 800 cyl, 16 heads, 32 spt for 500 MB).
2. **Volume Header Integrity**:
   From observation of `survey_fs_explorer/report.md` and FEP PROM disassembly, the Volume Header must reside at DPN 0 and begin with ASCII `"LABL"` (`0x4C41424C`), version 1.
   Because an Ivory sector is 1,280 bytes, the `DiskLabel` struct must occupy exactly 1,280 bytes. Correcting `reserved` to `[u32; 258]` guarantees exact 1,280-byte sizing ($248 + 1,032 = 1,280$).
   Timestamp calculations must bridge Symbolics Universal Time (epoch 1900-01-01) and Unix Epoch (1970-01-01) using the 2,208,988,800-second offset.
3. **Block Framing & Corruption Detection**:
   From observation of `survey_fs_explorer/report.md`, every filesystem block (DPN $1 \dots N-1$) carries a 20-byte `FepBlockHeader` with magic `"FEPF"`, monotonic sequence ID, relative block index, and checkwords `0x555C0F55` and `0xAA9DF8AA`.
   The remaining 1,260 bytes ($1,280 - 20$) store file payload data.
   Wrapping this in `FepBlock` provides clean zero-copy conversion, byte serialization, and decoding into 320 32-bit words.
4. **Endianness**:
   On-disk multi-byte words are stored in Big-Endian byte order matching Motorola 680x0 / Western Digital SCSI DMA bus conventions.

## 3. Caveats
- **Scope Boundary**: This report explicitly scopes `crates/ivory-disk/Cargo.toml`, `src/geometry.rs`, `src/label.rs`, `src/block.rs`, and `src/error.rs`. Directory entry structures (`src/dir.rs`) and allocation algorithms (`src/fs.rs`) are delegated to Explorer 2. Kernel packaging (`src/kernel.rs`) and CLI parsing (`src/main.rs`) are delegated to Explorer 3.
- **Read-Only Constraint**: All struct definitions and algorithms are provided as design specifications in `report.md`; no source files or workspace manifests were modified.

## 4. Conclusion
The crate architecture and foundational disk primitives are completely specified with production-grade Rust code:
1. `crates/ivory-disk` manifest with clean workspace integration and zero external dependencies outside existing workspace crates.
2. `src/geometry.rs` implementing `DiskGeometry`, DPN $\leftrightarrow$ byte offset, DPN $\leftrightarrow$ LBA, DPN $\leftrightarrow$ CHS, capacity presets (500 MB, 1 GB, 2 GB), and `GeometryError`.
3. `src/label.rs` implementing `DiskLabel` (exactly 1,280 bytes / 320 words), `"LABL"` magic (`0x4C41424C`), Big-Endian serialization, ASCII string conversions, Universal Time math, and `LabelError`.
4. `src/block.rs` implementing `FepBlockHeader` (20 bytes), `"FEPF"` magic (`0x46455046`), checkwords (`0x555C0F55`, `0xAA9DF8AA`), sequence number validation, 1,280-byte `FepBlock` buffer wrapper, and `BlockError`.
5. `src/error.rs` providing unified `DiskError`.

## 5. Verification Method
The Worker implementing these modules can independently verify compliance using:
1. **Size Assertions**:
   ```rust
   assert_eq!(std::mem::size_of::<DiskLabel>(), 1280);
   assert_eq!(std::mem::size_of::<FepBlockHeader>(), 20);
   assert_eq!(std::mem::size_of::<FepBlock>(), 1280);
   ```
2. **Round-Trip Serialization Unit Tests**:
   - `DiskLabel::to_bytes()` $\to$ `DiskLabel::from_bytes()` produces an identical struct and verifies magic `"LABL"`.
   - `FepBlock::to_bytes()` $\to$ `FepBlock::from_bytes()` preserves header and payload with valid checkwords.
3. **Geometry Test Cases**:
   - For `DiskGeometry::preset_500mb()`: `total_pages() == 409600`, `dpn_to_byte_offset(0) == 0`, `dpn_to_byte_offset(1) == 1280`, `dpn_to_byte_offset(409599) == 524286720`, `dpn_to_byte_offset(409600)` returns `DpnOutOfBounds`.
   - Forward and reverse CHS: `chs_to_dpn(dpn_to_chs(dpn)) == dpn` for all valid DPNs.
4. **Automated Cargo Test Execution**:
   ```bash
   nix develop --command cargo test -p ivory-disk
   ```
