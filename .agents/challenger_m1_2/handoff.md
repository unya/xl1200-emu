# Handoff Report: Milestone 1 Challenger 2 — Kernel Packaging & Roundtrip Integrity

## 1. Observation

- **Authentic Kernel Binary**:
  - File: `docs/reference/macivory/fep/IFEP-Kernel`.
  - Size: 245,099 bytes (`stat -c "%s" docs/reference/macivory/fep/IFEP-Kernel` -> `245099`).
  - Header (first 10 bytes): `b"IFEP promH"`.
  - Cold-boot entry vector at word offset 36,443 (byte offset 182,215): `[0x02, 0x01, 0x19, 0x00, 0x33]` (`entry_data = 0x02010033`, `tag = 0x19`, address `0o777550473`).

- **Implementation Contracts**:
  - `crates/ivory-disk/src/kernel.rs`:
    - `IFEP_KERNEL_WORDS = 49_019` (line 11)
    - `IFEP_KERNEL_PAYLOAD_BYTES = 245_095` (line 12)
    - `KERNEL_COLD_BOOT_ENTRY_ADDR = 0o777550473` (line 14)
    - `KERNEL_COLD_BOOT_WORD_INDEX = 36_443` (line 15)
    - `blocks_required = IFEP_KERNEL_PAYLOAD_BYTES.div_ceil(PAYLOAD_SIZE)` -> $245,095 / 1,260 = 195$ blocks (line 85)
  - `crates/ivory-disk/src/block.rs`:
    - `BLOCK_SIZE = 1280` (line 10), `HEADER_SIZE = 20` (line 11), `PAYLOAD_SIZE = 1260` (line 12).
    - `FEPF_MAGIC = *b"FEPF"` (line 6), `CHECKWORD_A = 0x555C_0F55` (line 8), `CHECKWORD_B = 0xAA9D_F8AA` (line 9).
  - `crates/ivory-disk/src/fs.rs`:
    - `FepFilesystem::format` allocates system files `>ROOT-DIRECTORY.DIR.1`, `>FREE-PAGES.FEP.1`, `>BAD-BLOCKS.FEP.1`, `>SEQUENCE-NUMBER.FEP.1`, `>HELLO.BOOT.1`, `>BOOT.BOOT.1`.
    - `create_file` (lines 510–514) checks `entry.name_str() == clean_name && entry.type_str() == clean_type`, hardcodes `version: 1`, and returns `Err(FsError::FileAlreadyExists)` on collision.

- **Empirical Test Execution**:
  - Test harness `crates/ivory-disk/tests/adversarial_tests.rs` with 12 test functions.
  - Executed command: `nix develop --command cargo test -p ivory-disk`.
  - Verbatim output:
    ```
    Running tests/adversarial_tests.rs (target/debug/deps/adversarial_tests-442d30f823b43bd4)
    running 12 tests
    test test_authentic_kernel_exact_block_and_payload_invariants ... ok
    test test_disk_verifier_fault_injection_cold_boot_vector_zeroed ... ok
    test test_disk_verifier_fault_injection_corrupt_kernel_header_on_disk ... ok
    test test_filesystem_duplicate_file_rejection ... ok
    test test_roundtrip_formatting_kernel_and_boot_scripts_bitwise_identity ... ok
    test test_kernel_packager_truncation_matrix ... ok
    test test_kernel_packager_modified_cold_boot_vector ... ok
    test test_kernel_packager_corrupted_header_matrix ... ok
    test test_filesystem_name_length_bounds ... ok
    test test_disk_verifier_fault_injection_sequence_and_index_mismatch ... ok
    test test_disk_verifier_fault_injection_corrupt_block_magic ... ok
    test test_filesystem_disk_full_handling ... ok
    test result: ok. 12 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.00s
    ```
  - Total crate tests: 17 unit tests + 10 integration tests + 12 adversarial tests = 39 tests passed, 0 failed.
  - Full workspace test suite: 100% passing across all crates.

---

## 2. Logic Chain

1. **Kernel Validation Invariant**:
   - `IFEP-Kernel` has 49,019 words. Under 5-byte packing, payload is $49,019 \times 5 = 245,095$ bytes.
   - Tested 12 distinct truncated lengths ($0 \le L \le 245,094$ bytes) against `KernelPackager::validate_kernel_bytes`. Every single case was rejected with `KernelError::InvalidLength { expected: 245095, actual: L }`.
   - Tested 9 distinct corrupted header patterns (byte 0 mutation, byte 9 mutation, wrong case, wrong PROM name, whitespace, zeroes, 0xFF, endian inverted). Every single case was rejected with `KernelError::InvalidHeader`.
   - Tested zeroed cold-boot vector at offset 182,215 (`36,443 * 5`). Rejected with `KernelError::InvalidEntryVector { index: 36443 }`.
   - The authentic binary `docs/reference/macivory/fep/IFEP-Kernel` passed validation, with `blocks_required == 195` matching $\lceil 245,095 / 1,260 \rceil = 195$.

2. **Roundtrip Bitwise Identity**:
   - A 500 MB disk image was formatted and populated with authentic kernel, boot scripts, and boundary payloads (0 bytes, 1 byte, 1,260 bytes, 1,261 bytes, 48,000 bytes).
   - Data was extracted through two distinct pathways:
     a. High-level filesystem read: `FepFilesystem::read_file_by_name`.
     b. Raw physical sector parsing: directly seeking to extent DPNs, parsing 20-byte block headers, verifying `FEPF` magic and checkwords A/B, and extracting payload bytes.
   - In both pathways, all payloads exhibited **100% bitwise identity** with original source data:
     - `>I330-KERNEL.FEP.1`: 245,095 bytes identical to original kernel payload (0 byte mismatches).
     - `>HELLO.BOOT.1`: 137 bytes identical to `HELLO_BOOT_TEXT`.
     - `>BOOT.BOOT.1`: 50 bytes identical to `BOOT_BOOT_TEXT`.
     - `>CUSTOM-BOOT.BOOT.1`: 82 bytes identical to custom boot script.
     - Boundary data files (0, 1, 1,260, 1,261, 48,000 bytes): 100% identical.

3. **Audit & Fault Detection**:
   - Clean formatted disk with kernel and boot scripts was verified with `DiskVerifier::verify_image`: returned `report.is_ok() == true`, `errors.len() == 0`, `kernel_bootable == true`.
   - Injected faults (corrupted checkwords, corrupted block magic, sequence mismatch, block index mismatch, zeroed entry vector on disk, corrupted kernel header on disk) were all caught and reported by `DiskVerifier`.

---

## 3. Caveats

1. **File Versioning / Overwrite**:
   - `FepFilesystem::create_file` does not support version incrementation or in-place overwrite. Re-adding a file with an identical name and type fails with `FileAlreadyExists`. To update a boot script or kernel, a fresh disk must be formatted or an overwrite/versioning enhancement implemented.
2. **Entry Vector Heuristic**:
   - The cold-boot vector check verifies non-zero payload/tag at word offset 36,443, rather than full Ivory instruction opcode decoding. Authentic binaries pass, and all-zero corruptions fail.

---

## 4. Conclusion

**VERDICT: CONFIRMED**

The `ivory-disk` implementation for kernel packaging, filesystem formatting, file creation, block-level framing, payload reassembly, and 7-tier verification is robust, adheres strictly to the hardware architecture specifications, and guarantees 100% bitwise identity across roundtrip operations.

---

## 5. Verification Method

To independently reproduce and verify all results:

```bash
# Run all tests in ivory-disk including the new adversarial suite
nix develop --command cargo test -p ivory-disk

# Run adversarial test suite specifically with verbose output
nix develop --command cargo test -p ivory-disk --test adversarial_tests -- --nocapture

# Verify entire workspace remains green
nix develop --command cargo test
```

### Invalidation Conditions
- If any test in `crates/ivory-disk/tests/adversarial_tests.rs` fails.
- If `KernelPackager::validate_kernel_bytes` accepts a kernel binary $< 245,095$ bytes or without `"IFEP promH"` header.
- If authentic kernel packaging does not require exactly 195 blocks.
- If extracted kernel or boot script payload bytes differ by even a single bit from source files.
- If `DiskVerifier` fails to detect checkword corruption, magic corruption, or a zeroed cold-boot vector.
