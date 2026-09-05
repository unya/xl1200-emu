# Milestone 2 Reviewer 1 Handoff Report: WD33C93A SCSI Interface & State Machine Conformance

## 1. Observation

- **Source Code Inspected**:
  - `crates/xl1200-emu/src/hw/scsi_wd33c93.rs` (396 lines):
    - Physical PMA mappings: SASR (`0x00884001`), SCMD (`0x00880600`), Merlin DMA (`0x0088a0e8`), INT ACK (`0x0088ff86`), I-Bus CSR (`0x00880036`).
    - Sector geometry constants: `SECTOR_BYTES = 1280`, `SECTOR_WORDS32 = 320`, `SECTOR_IVORY_WORDS = 256`.
    - ASR bit flags: `INT = 1 << 7`, `LST = 1 << 6`, `BSY = 1 << 5`, `CIP = 1 << 4`, `DBR = 1 << 0`.
    - Reset sequence: Command `0x00` writes advanced features status `0x01` to registers `0x17` and `0x18`, asserts `ASR.INT` (`0x81`), sets `interrupt_asserted = true`.
    - Status read: Reading register `0x18` or `0x17` via SCMD clears `ASR.INT` and deasserts `interrupt_asserted`.
    - CDB processing:
      - `TEST UNIT READY` (`0x00`): Sets status `0x16` (Command Complete).
      - `INQUIRY` (`0x12`): Populates 36-byte payload (`"SYMBOLIC"`, `"XL1200 DISK     "`, `"0330"`), status `0x16`.
      - `READ(6)` (`0x08`): Extracts 21-bit LBA and sector count (count 0 = 256 sectors = 327,680 bytes), status `0x16`.
      - `READ(10)` (`0x28`): Extracts 32-bit LBA and 16-bit count, status `0x16`.
      - Unsupported opcodes: Sets status `0x22` (`CHECK_CONDITION`).
    - DMA unpacking: `transfer_dma_to_memory` unpacks 1,280-byte sectors into 320 32-bit big-endian words `(b0 << 24 | b1 << 16 | b2 << 8 | b3)` into guest RAM tagged with `DataType::Fixnum` and `CdrCode::Next`.
    - Target ID aliasing: Bidirectional synchronization between registers `0x15` and `0x16`.
  - `crates/xl1200-emu/src/hw/mod.rs` (163 lines):
    - `HardwareManager` wraps `scsi: RefCell<Wd33c93Controller>`, `esdi: RefCell<MerlinEsdiStub>`, `ibus: RefCell<MerlinIBusCsr>`, `interrupt_pending: Cell<bool>`.
    - Dispatches reads and writes to physical PMAs; clears `interrupt_pending` when `read_scmd` deasserts interrupt or when `MERLIN_INT_ACK_ADDR` is written.
  - `crates/xl1200-emu/src/bus.rs` (171 lines):
    - `normalize_pma` converts Zone 31 VMAs (`0xF888_xxxx`) to 27-bit PMAs (`0x0088_xxxx`).
    - Hardware routing integrates seamlessly with existing memory hierarchy without mutating `read_word(&self)` signature.
- **Empirical Test Verification**:
  - `nix develop --command cargo build --workspace`: Exit code 0 (clean build).
  - `nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests`: Exit code 0 (15 passed, 0 failed).
  - `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests`: Exit code 0 (85 passed, 0 failed).
  - `nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests`: Exit code 0 (85 passed, 0 failed).
  - `nix develop --command cargo test -p xl1200-emu --test standalone_tier3_combinations_tests`: Exit code 0 (20 passed, 0 failed).
  - `nix develop --command cargo test -p xl1200-emu --test standalone_tier4_scenarios_tests`: Exit code 0 (10 passed, 0 failed).
  - `nix develop --command cargo test -p xl1200-emu --test m2_storage_challenger1_tests`: Exit code 0 (18 passed, 0 failed).

## 2. Logic Chain

1. *From Dispatch Contract to Implementation Verification*: DISPATCH.md specified 5 concrete verification objectives for `crates/xl1200-emu/src/hw/scsi_wd33c93.rs`:
   - Address mapping (SASR, SCMD, DMA, INT ACK)
   - ASR bits and reset state machine
   - Reading register `0x18` clearing `ASR.INT` and IRQ line
   - CDB handling (TUR, INQUIRY, READ(6) count 0 = 256 sectors, READ(10))
   - 1280-byte sector DMA unpacking into 320 32-bit big-endian words
2. *From Implementation Review to Conformance*:
   - Direct code inspection confirms that each of these 5 features is implemented accurately according to the hardware specification in `PROJECT.md` and `docs/DEVELOPER_GUIDE.md`.
   - The register pointer masking (`& 0x1F`) prevents indexing panics into the internal register array.
   - The target ID aliasing (`0x15` <-> `0x16`) provides compatibility across different Symbolics and WD33C93 datasheet conventions.
   - The DMA memory unpacking accurately converts byte streams to 32-bit big-endian words with `DataType::Fixnum` tags, fulfilling the format required by Symbolics Ivory hardware.
3. *From Integrity Audit to Anti-Cheating Invariants*:
   - Audited the implementation and tests for integrity violations: no hardcoded test result returns, no dummy facades, no synthetic guest code injections, and no bypassed logic.
4. *From Automated Tests to Verification*:
   - Executed all required verification suites (`cargo build --workspace`, `m2_storage_integration_tests`, `standalone_tier1_tests`) and additional standalone tiers. All passed with 100% success.
5. *From Findings to Verdict*:
   - Three minor, non-blocking improvements were identified (DMA destination auto-increment, READ(10) register alignment, and LBA arithmetic overflow hardening).
   - Zero critical or major defects were found.
   - Verdict is **`APPROVE`**.

## 3. Caveats

- Full multi-track write path (`write_sector`) is stubbed/optional in `ScsiBlockDevice` as Milestone 2 specifically scopes the read-path emulation needed for FEP boot and kernel loading.
- As noted in Finding 1, `dma_buffer_addr` is not auto-incremented in `transfer_dma_to_memory`, meaning chunked multi-part DMA transfers must re-specify destination addresses if not done in a single transfer.

## 4. Conclusion

The Milestone 2 WD33C93A SCSI controller and DMA subsystem implementation (`crates/xl1200-emu/src/hw/scsi_wd33c93.rs`) is sound, complete, and verified.

**Verdict: APPROVE**

## 5. Verification Method

To independently reproduce the verification results, run:
```bash
# 1. Verify workspace compilation
nix develop --command cargo build --workspace

# 2. Run Milestone 2 storage integration test suite
nix develop --command cargo test -p xl1200-emu --test m2_storage_integration_tests

# 3. Run standalone Tier 1 test suite
nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests

# 4. Run standalone Tier 2 boundary test suite
nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests

# 5. Run Milestone 2 Challenger 1 stress tests
nix develop --command cargo test -p xl1200-emu --test m2_storage_challenger1_tests
```

Invalidation conditions:
- Any test failure in `m2_storage_integration_tests` or `standalone_tier1_tests`.
- Any mismatch in SASR/SCMD/DMA/INT_ACK address decoding.
- Any regression breaking `ASR.INT` deassertion upon reading register `0x18`.
- Any data corruption in 1280-byte sector DMA unpacking into 320 32-bit big-endian words.
