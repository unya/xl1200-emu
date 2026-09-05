# Handoff Report: Milestone 1 Explorer 3 — Kernel Packaging, CLI Interface & Verification

## 1. Observation

1. **Kernel Ground Truth (`docs/reference/macivory/fep/IFEP-Kernel`)**:
   - File length on disk is exactly 245,099 bytes.
   - Word count: 49,019 words in 5-byte packing ($49,019 \times 5 = 245,095$ bytes payload + 4 trailing padding bytes `[0xFF, 0xFF, 0xFF, 0xFF]`).
   - Bytes 0..10 verbatim: `[73, 70, 69, 80, 32, 112, 114, 111, 109, 72]` which decodes directly to ASCII `"IFEP promH"`.
   - When decoded via `ivory_rom::RomImage::from_bytes`:
     - Word 0: `data = 0x49465020` (ASCII `"IFP "`), `tag = 5` (`0o05`), `cdr = 1`.
     - Word 1: `data = 0x70726d48` (ASCII `"prmH"`), `tag = 47` (`0o57`), `cdr = 1`.
   - Cold-boot entry vector offset:
     In `crates/xl1200-emu/src/macivory.rs` lines 48-55:
     `DEVICE_PROM_WORDS = 17120` (`0o41340`).
     `KERNEL_RAM_BASE = BOOT_ROM_BASE + DEVICE_PROM_WORDS = 0o777441340`.
     In `anti_cheating_audit_tests.rs` lines 135-141:
     Reset vector in Device-PROM at word offset `0x40` has `data = 0x00f8d13b`.
     Lower 19 bits `& 0x7FFFF` yield word offset `0xd13b` (decimal 53,563 words).
     Target entry address: `0o777400000 + 53,563 = 0o777550473` (`COPROCESSOR_BOOT_ENTRY`).
     Offset within `IFEP-Kernel`: $53,563 - 17,120 = \mathbf{36,443}$ words.
     Byte offset in `IFEP-Kernel`: $36,443 \times 5 = 182,215$ bytes.
     Word 36,443 contents: `b0=0x02, b1=0x01, tag=0x19, b3=0x00, b4=0x33` (`data = 0x02010033`, `tag = 0o31`, `cdr = 0`).

2. **FEP Filesystem Block Geometry (`survey_fs_explorer/report.md`, `disk-definitions.lisp`)**:
   - 1 Ivory page / sector = 1,280 bytes (320 32-bit words).
   - `FepBlockHeader`: 20 bytes (5 32-bit words):
     - `magic: [u8; 4] = *b"FEPF"` (`0x46455046`)
     - `sequence_number: u32` (BE)
     - `block_index_in_file: u32` (BE, 0-indexed)
     - `checkword_a: u32 = 0x555C0F55` (`0o2527007525`)
     - `checkword_b: u32 = 0xAA9DF8AA` (`0o5250770252`)
   - Data payload per block: $1280 - 20 = 1260$ bytes.
   - Blocks required for `IFEP-Kernel`: $\lceil 245,095 / 1260 \rceil = 195$ blocks.

3. **Workspace Dependencies (`Cargo.toml`)**:
   - `clap = { version = "4.5", features = ["derive"] }` is present in root `workspace.dependencies`.
   - `thiserror = "1.0"` and `anyhow = "1.0"` are present in root `workspace.dependencies`.
   - `ivory-core` and `ivory-rom` provide `Word`, `Address`, `RomImage`, and `CdrCode`.

---

## 2. Logic Chain

1. **Kernel Validation Invariant**:
   - Observation 1 establishes that authentic `IFEP-Kernel` has size 245,099 bytes (245,095 payload bytes), starts with ASCII `"IFEP promH"` in its first 10 bytes, and has its cold-boot entry point at word offset 36,443 targeting `0o777550473`.
   - Therefore, `KernelPackager::validate_kernel_bytes` must verify these three ground truths: length $\ge 245,095$, header matches `"IFEP promH"`, and word offset 36,443 is non-zero and maps to `0o777550473`. Any image violating these checks must be rejected with `KernelError`.

2. **Block Packetization Invariant**:
   - Observation 2 establishes that each 1280-byte disk sector carries a 20-byte `FepBlockHeader` with magic `"FEPF"`, file sequence number, block index, and checkwords (`0x555C0F55`, `0xAA9DF8AA`), leaving 1260 bytes for file payload.
   - Therefore, writing the 245,095 payload bytes of `IFEP-Kernel` requires exactly 195 blocks ($194 \times 1260 + 655$ bytes, with 605 zero-padding bytes in block 194).
   - Each block must have `block_index_in_file` set sequentially from 0 to 194, and `sequence_number` matching the directory entry.

3. **CLI Design Invariant**:
   - Observation 3 shows `clap` with `derive` is available across the workspace.
   - The five subcommands (`format`, `add-kernel`, `add-file`, `ls`, `verify`) map directly to the requirements in `DISPATCH.md` and `ORIGINAL_REQUEST.md §R1`, allowing end-to-end management and validation of virtual disks without ad-hoc scripts.

4. **Self-Audit Verification Invariant**:
   - A corrupt disk image or mismatched checkword will cause the physical FEP 3.30 PROM bootloader to halt with fatal `%halt` barriers or condition crashes (`PINCONSISTENT-FEPFS-ERROR`).
   - Therefore, `DiskVerifier` must perform a comprehensive 7-tier audit (Label & Geometry, Directory Entries, Extent Non-Overlap, Block Checkwords, Free Page Bitmap Consistency, Kernel Bootability, and Stream Readability) before an image is passed to `xl1200-emu`.

---

## 3. Caveats

1. **Trailing Padding in `IFEP-Kernel`**:
   The disk file `docs/reference/macivory/fep/IFEP-Kernel` has 245,099 bytes, which includes 4 trailing padding bytes (`[0xFF, 0xFF, 0xFF, 0xFF]`). The packager extracts the exact $49,019 \times 5 = 245,095$ payload bytes for disk storage.
2. **Directory Table Capacity**:
   In the initial format implementation, `root_dir_length` is 4 pages ($4 \times 1280$ bytes), supporting up to $\sim 48$ file entries with extent lists. Dynamic directory expansion is deferred to future filesystem enhancements.
3. **Partition Files**:
   Partitions such as `>PAGE.PAGE.1` (swap space) are allocated as standard FEP files. Creating large multi-gigabyte page files should use sparse allocation or extent runs to avoid excessive image initialization times.

---

## 4. Conclusion

The design for `src/kernel.rs`, `src/main.rs`, and `src/verify.rs` in `crates/ivory-disk` is complete and fully specified in `/home/pl/projects/ivory/.agents/explorer_m1_3/report.md`:
1. `src/kernel.rs` enforces strict validation of `IFEP-Kernel` (49,019 words, `"IFEP promH"`, entry vector `0o777550473`), packages it into 195 1280-byte blocks with `FepBlockHeader`, and sets `DiskLabel.kernel_path`.
2. `src/main.rs` provides a clap-derived CLI binary implementing `format`, `add-kernel`, `add-file`, `ls`, and `verify`.
3. `src/verify.rs` provides a 7-tier self-audit verifying label geometry, directory entries, extent non-overlap, block headers (`"FEPF"`, `0x555C0F55`, `0xAA9DF8AA`), bitmap consistency, and stream readability.
4. Comprehensive test scenarios and implementation blueprints have been documented for the Worker.

---

## 5. Verification Method

To verify the investigation and plan independently:
1. **Inspect Target Report**:
   `view_file /home/pl/projects/ivory/.agents/explorer_m1_3/report.md`
2. **Verify Kernel Ground Truth**:
   ```bash
   python3 -c '
   with open("docs/reference/macivory/fep/IFEP-Kernel", "rb") as f:
       data = f.read()
   assert len(data) == 245099
   assert data[:10] == b"IFEP promH"
   # Word 36443 offset = 36443 * 5 = 182215
   assert len(data[182215:182220]) == 5
   print("IFEP-Kernel binary ground truth verified!")
   '
   ```
3. **Verify Workspace Compilation**:
   ```bash
   nix develop --command cargo check --workspace
   ```
4. **Invalidation Conditions**:
   - `IFEP-Kernel` size is not 245,099 bytes.
   - Header at offset 0 is not `"IFEP promH"`.
   - Entry point offset $53,563 - 17,120 \ne 36,443$ words.
