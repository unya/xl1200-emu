# Milestone 1 Reviewer 1 & Critic Report: Foundational Disk Layouts

**Target**: `crates/ivory-disk` foundational modules (`src/geometry.rs`, `src/label.rs`, `src/block.rs`, `src/error.rs`)  
**Reviewer Profile**: Milestone 1 Reviewer 1 (Roles: Reviewer, Adversarial Critic)  
**Date**: 2026-09-05  
**Working Directory**: `/home/pl/projects/ivory/.agents/reviewer_m1_1/`

---

## Review Summary

**Verdict**: **APPROVE**

All four foundational modules (`geometry.rs`, `label.rs`, `block.rs`, `error.rs`) strictly implement the authentic Symbolics Ivory XL1200 disk layouts, checkwords, and geometry invariants. Binary representations, field offsets, Big-Endian serializations, and checkword algorithms conform exactly to specification without shortcuts, facade mocks, or integrity violations. All workspace targets compile cleanly and all unit, integration, adversarial, and standalone emulator tests pass with zero failures.

---

## Detailed Findings

### Minor Finding 1: Potential Arithmetic Overflow in `DiskGeometry::new()` and `total_pages()`
- **What**: `DiskGeometry::new()` validates that cylinders, heads, and sectors_per_track are non-zero, but does not assert that their product fits within a 32-bit integer (`u32`).
- **Where**: `crates/ivory-disk/src/geometry.rs`, lines 51–71 and line 137.
- **Why**: Calling `DiskGeometry::new(u32::MAX, 16, 32, 1280)` will trigger an integer overflow in debug mode or arithmetic wraparound in release mode when `total_pages()` (`self.cylinders * self.heads * self.sectors_per_track`) is invoked.
- **Suggestion**: Use `checked_mul` or assert `(cylinders as u64) * (heads as u64) * (sectors_per_track as u64) <= u32::MAX as u64` in `DiskGeometry::new()`.

### Minor Finding 2: High Disk Size Truncation in `DiskGeometry::from_size_mb()`
- **What**: `DiskGeometry::from_size_mb` computes `total_pages = (total_bytes / 1280) as u32`.
- **Where**: `crates/ivory-disk/src/geometry.rs`, line 113.
- **Why**: For disk sizes exceeding ~5.24 TB (`size_mb >= 5_242_880`), `total_bytes / 1280` exceeds `u32::MAX` (4,294,967,295 pages) and silently truncates when cast `as u32`.
- **Suggestion**: Add a boundary check returning `GeometryError::InvalidDimensions("Disk capacity exceeds 32-bit page address space".to_string())` if `total_bytes / 1280 > u32::MAX as u64`.

### Minor Finding 3: Non-Bijective LBA Mapping for Odd DPNs in 512-Byte Sector Mode
- **What**: `dpn_to_lba` and `lba_to_dpn` in 512-byte sector mode use integer division (`(dpn * 5) / 2` and `(lba * 2) / 5`).
- **Where**: `crates/ivory-disk/src/geometry.rs`, lines 188 and 205.
- **Why**: Because 1 Ivory page is 1,280 bytes = 2.5 sectors of 512 bytes, `dpn = 1` maps to `lba = 2`, but `lba_to_dpn(2)` maps back to `dpn = 0`. Single-page translation is lossy for odd DPNs unless transfers are aligned to 2 pages (5 sectors = 2,560 bytes).
- **Suggestion**: Add a doc comment or return an alignment error indicating that 512-byte sector transfers must be 2-page aligned (even DPNs).

### Minor Finding 4: Unchecked Multiplication in `DiskLabel::validate()`
- **What**: `DiskLabel::validate()` calculates `let expected_pages = self.cylinders * self.heads * self.sectors_per_track;`.
- **Where**: `crates/ivory-disk/src/label.rs`, line 192.
- **Why**: Corrupted or maliciously crafted disk image labels could trigger arithmetic overflow during validation.
- **Suggestion**: Use `self.cylinders.checked_mul(self.heads).and_then(|v| v.checked_mul(self.sectors_per_track))` to safely return `GeometryMismatch` if overflow occurs.

---

## Verified Claims

1. **`DiskLabel` Exact Footprint (1,280 Bytes)**:
   - **Claim**: `DiskLabel` occupies exactly 1,280 bytes (248 defined + 258 `u32` reserved = 1,032 bytes).
   - **Method**: Verified field-by-field layout in `crates/ivory-disk/src/label.rs`.
     - Header offsets: `magic` (4B, 0..4), `version` (4B, 4..8), `pack_name` (32B, 8..40), `creator` (32B, 40..72), `creation_timestamp` (4B, 72..76), `modification_timestamp` (4B, 76..80), `cylinders` (4B, 80..84), `heads` (4B, 84..88), `sectors_per_track` (4B, 88..92), `total_pages` (4B, 92..96), `bytes_per_sector` (4B, 96..100), `root_dir_start_dpn` (4B, 100..104), `root_dir_length` (4B, 104..108), `free_pages_start_dpn` (4B, 108..112), `bad_blocks_start_dpn` (4B, 112..116), `seq_num_start_dpn` (4B, 116..120), `kernel_path` (64B, 120..184), `color_startup_path` (64B, 184..248).
     - Defined sum: $4+4+32+32+4\times 10+64+64 = 248$ bytes.
     - Reserved padding: `[u32; 258]` = $258 \times 4 = 1,032$ bytes (248..1280).
     - Total: $248 + 1,032 = 1,280$ bytes = `LABEL_SIZE_BYTES`.
     - `std::mem::size_of::<DiskLabel>()` is exactly 1,280 bytes with natural 4-byte alignment and 0 compiler padding bytes.
   - **Verdict**: PASS.

2. **`DiskLabel` Magic Signature ("LABL" / `0x4C41424C`)**:
   - **Claim**: Label magic is `"LABL"` (`0x4C41424C`).
   - **Method**: Checked `LABEL_MAGIC = *b"LABL"`, `LABEL_MAGIC_U32 = 0x4C41424C`. Checked big-endian byte order `[0x4C, 0x41, 0x42, 0x4C]`. Deserialization enforces `magic == LABEL_MAGIC`.
   - **Verdict**: PASS.

3. **`FepBlockHeader` Exact Size (20 Bytes) and Checkwords**:
   - **Claim**: `FepBlockHeader` is exactly 20 bytes with `"FEPF"` (`0x46455046`) and checkwords `0x555C0F55` and `0xAA9DF8AA`.
   - **Method**: Checked `FepBlockHeader` structure in `crates/ivory-disk/src/block.rs`:
     - Fields: `magic` (4B), `sequence_number` (4B), `block_index_in_file` (4B), `checkword_a` (4B), `checkword_b` (4B) = 20 bytes = `HEADER_SIZE`.
     - Checkword constants: `CHECKWORD_A = 0x555C_0F55`, `CHECKWORD_B = 0xAA9D_F8AA`.
     - Big-Endian serialization and deserialization across offsets `0..4`, `4..8`, `8..12`, `12..16`, `16..20`.
     - Validation: `header.validate()` checks `magic`, `checkword_a`, and `checkword_b`.
   - **Verdict**: PASS.

4. **`FepBlock` Exact Footprint (1,280 Bytes)**:
   - **Claim**: `FepBlock` is exactly 1,280 bytes (20B header + 1,260B payload).
   - **Method**: Checked `BLOCK_SIZE = 1280`, `HEADER_SIZE = 20`, `PAYLOAD_SIZE = 1260`. Checked `to_bytes` copies 20B header and 1260B payload. `to_words32` maps exactly to 320 Big-Endian `u32` words.
   - **Verdict**: PASS.

5. **Universal Time Conversion Precision**:
   - **Claim**: Universal Time conversion uses the exact Symbolics offset of 2,208,988,800 seconds between 1900-01-01 and 1970-01-01.
   - **Method**: Verified astronomical calculation ($70 \times 365 + 17 \text{ leap days} = 25,567 \text{ days} \times 86,400 = 2,208,988,800$ seconds). Roundtrip tests pass in `test_label_time_conversion`.
   - **Verdict**: PASS.

6. **Workspace Build & Test Commands**:
   - **Commands**:
     - `nix develop --command cargo build --workspace` -> Clean exit code 0.
     - `nix develop --command cargo test -p ivory-disk` -> 39 passed (17 unit + 12 adversarial + 10 integration), 0 failed, 0 ignored.
     - `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests` -> 85 passed, 0 failed, 0 ignored.
   - **Verdict**: PASS.

7. **Integrity Violation Check**:
   - **Criteria**: No hardcoded test returns, dummy/facade implementations, bypassed work, or synthetic test cheats in `crates/ivory-disk`.
   - **Method**: Inspected complete source code of `geometry.rs`, `label.rs`, `block.rs`, and `error.rs`. Logic executes real bitwise, binary serialization, validation, and geometry math.
   - **Verdict**: PASS (No integrity violations).

---

## Adversarial Review & Challenge Summary

**Overall Risk Assessment**: **LOW**

### Challenges & Stress Tests

#### Challenge 1: SCSI Sector Fault Injection & Stuck Data Lines
- **Assumption Challenged**: Checkwords `0x555C0F55` and `0xAA9DF8AA` effectively detect line faults, floating bus states, and sector corruption.
- **Attack Scenario**: Corrupt arbitrary bits in `checkword_a` or `checkword_b` on disk images.
- **Result**: Tested in `test_fep_block_corrupted_checkword`, `test_disk_verifier_corrupt_checkword_detection`, and `test_disk_verifier_fault_injection_corrupt_block_magic`. Deserialization and verifier immediately fail with `CheckwordAMismatch` / `CheckwordBMismatch`.
- **Verdict**: PASS.

#### Challenge 2: Truncated Buffer Deserialization
- **Assumption Challenged**: Deserialization functions never panic on truncated buffers or malformed byte slices.
- **Attack Scenario**: Pass buffers shorter than 1,280 bytes to `DiskLabel::from_bytes` or `FepBlock::from_bytes`, or shorter than 20 bytes to `FepBlockHeader::from_bytes`.
- **Result**: Deserializers perform strict length checks before reading slices (`buf.len() < LABEL_SIZE_BYTES`, etc.) and return typed `BufferTooShort` errors.
- **Verdict**: PASS.

#### Challenge 3: String Overflow in Fixed-Width Label Fields
- **Assumption Challenged**: Fixed-width ASCII fields (pack name 32B, creator 32B, kernel path 64B) handle oversized input safely.
- **Attack Scenario**: Provide strings exceeding max length.
- **Result**: `set_pack_name` and `set_kernel_path` return `LabelError::StringOverflow` without buffer overruns or corrupting adjacent struct fields.
- **Verdict**: PASS.

#### Challenge 4: Non-UTF-8 Characters in Fixed-Width Fields
- **Assumption Challenged**: Decoding ASCII fields gracefully handles arbitrary non-UTF-8 binary data.
- **Attack Scenario**: Read label with raw 8-bit bytes in `pack_name` or `creator`.
- **Result**: `decode_ascii_field` falls back to `String::from_utf8_lossy(slice).trim_end().to_string()`, preventing panics.
- **Verdict**: PASS.

---

## Coverage Gaps
- **512-byte Sector SCSI Emulation**: Disk images in the current pipeline exclusively use native 1280-byte sector formatting (`SECTOR_SIZE_1280`). 512-byte sector support is provided in `geometry.rs` as a conversion helper, but is not currently used by virtual disk images. Risk level: LOW. Recommendation: Accept risk for Milestone 1; refine multi-sector 512-byte block buffering if 512-byte host drives are supported later.

---

## Unverified Items
- None within the scope of Milestone 1 Reviewer 1.
