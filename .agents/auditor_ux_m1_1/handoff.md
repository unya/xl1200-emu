# Handoff Report: Forensic Integrity Audit of Milestone 1

**Agent:** `teamwork_preview_auditor` (`.agents/auditor_ux_m1_1`)  
**Parent / Orchestrator:** `bf391ea3-ffb9-4ec1-8b42-2478354ff5d2`  
**Date:** 2026-09-08  
**Handoff Type:** Hard (Audit Complete)

---

## 1. Observation

1. **Working Copy Changes**:
   Inspected git / jujutsu working copy status (`jj diff --no-pager crates/`):
   - `crates/xl1200-emu/src/life_support/comm_area.rs`:
     - Lines 96–97: Added constants `RESET_REQUEST_COUNT: u32 = 188;` and `DEVICE_PROM_RESET_REQUEST_COUNT: u32 = 195;`.
     - Lines 364–365: Initialized slot 195 (`DEVICE_PROM_RESET_REQUEST_COUNT`) to 0 in `initialize_comm_area`.
   - `crates/xl1200-emu/src/life_support/mod.rs`:
     - Lines 75–83: Added `SOLSTICE_DEVICE_PROM_WORDS: u32 = 18464`, `UX1200_KERNEL_RAM_START = 0o777444040`, `UX1200_KERNEL_RAM_END = 0o777603632`, `DEVICE_PROM_RESET_REQUEST_COUNT_SLOT = 195`.
     - Lines 105–115: Added `LifeSupportManager::compute_rom_base(bus, personality) -> u32` dynamically returning `bus.rom.word_count()`.
     - Lines 203 & 229: Used `compute_rom_base` in `init` and `load_kernel_rom`.
     - Lines 306–314: In `poll`, incremented slot 195 on `ResetRequest::BootReset | ResetRequest::DevicePROMReset` and reset `kernel_chunk_offset = 0` on `BootReset`.
     - Added unit tests `test_device_prom_reset_request_count_tracking` and `test_dynamic_prom_sizing_ux1200`.
   - `crates/xl1200-emu/src/main.rs`:
     - Lines 120–128: Configured default `--rom` to `"genera-original/sun/sun-ux-support/ifep/solstice-device.prom"` when `--ux1200` is active.
   - `crates/xl1200-emu/tests/e2e_fep_tests.rs`:
     - Added 3 integration tests:
       - `test_tier4_ux1200_authentic_rom_and_kernel_memory_mapping` (lines 776–825)
       - `test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping` (lines 828–867)
       - `test_tier3_ux1200_device_prom_reset_request_count_tracking` (lines 870–912)

2. **Source Code Inspection for Synthetic Code & Fake Strings**:
   - Grep for fake prompt strings (`"FEP> "`, `"Machine Status"`, etc.) across all worker diff lines returned zero matches.
   - Grep for banned synthetic bootloader symbols or synthetic instruction arrays in runtime paths returned zero matches.
   - Ran `anti_cheating_audit_tests`:
     ```text
     running 3 tests
     test test_authentic_binaries_exist_and_unmodified ... ok
     test test_no_synthetic_fep_string_emitters_in_src ... ok
     test test_no_banned_mock_bootloader_symbols_in_src ... ok
     test result: ok. 3 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 0.01s
     ```

3. **Authentic Binary Execution**:
   - `solstice-device.prom` (18,464 words, 92,322 bytes) is loaded from `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`.
   - `IFEP-Kernel` (49,019 words, 245,099 bytes) is loaded from `docs/reference/macivory/fep/IFEP-Kernel`.
   - In `test_tier4_ux1200_authentic_rom_and_kernel_memory_mapping`:
     - Solstice reset vector at `0o777400100` is `0x00f88e40` (`target_idx = 0x8e40 = 36,416` words).
     - Target address is `Address::BOOT_ROM_START + 0o107100 = Address(0o777507100)`.
     - Kernel RAM base is `0o777444040` (`0o777400000 + 18,464`).
     - Offset within `IFEP-Kernel` is $36,416 - 18,464 = 17,952$ (`0o43040`).
     - Word at `0o777507100` matches authentic `IFEP-Kernel` word 17,952.

4. **Independent Test Execution**:
   - Command: `nix develop --command cargo test --test e2e_fep_tests`
     - Result: `22 passed; 0 failed; 0 ignored; finished in 10.76s`.
   - Command: `nix develop --command cargo test --workspace -- --test-threads=2`
     - Result: Exit code 0, all unit and integration tests across all workspace crates (`ivory-core`, `ivory-disasm`, `ivory-disk`, `ivory-rom`, `ivory-tape`, `xl1200-emu`) passed cleanly.

5. **Empirical Execution of CLI `--ux1200`**:
   - Invocation: `nix develop --command cargo run --bin xl1200-emu -- --ux1200 -s 10 -t --no-gui`
   - Output:
     ```text
     ============================================================
      Symbolics UX1200 Coprocessor Emulator (Solstice / SunOS Personality)
     ============================================================
     [*] Platform Model: UX1200 (Solstice / Unix Coprocessor Mode)
     [*] Loading Boot ROM from: genera-original/sun/sun-ux-support/ifep/solstice-device.prom
     [*] Boot ROM mapped at: 0o0777400000 - 0o0777577777
     [*] CPU Reset Vector (0o777400100): [Next:34:0x00f88e40]
     [*] Embedded Life-Support (UX1200) initialized at embCommunicationArea: 0o001011000
     [*] Virtual device channels: ColdLoad, Console/X11, Disk, HostFile, Network, SCSI, RPC linked in channel_table
     [*] BootROM communications area initialized at: 0o777400000
     [*] FEP communications area initialized at: 0o001010000

     [*] Running batch mode: stepping 10 halfword instructions:
     [CYCLE 00000001] PC=0o0777507100:even [Word: [Jump:74:0x00261bfe], Inst: 0o415776]
       OP:    Truncate                 IMM[0xfe]
       STATE: SP=0o0000020000 FP=0o0000020000 LP=0o0000020000 TOS=[Next:24:0x00041200]
     Error: CPU execution error at cycle 0: NumericTypeException: division operands must be Fixnum, got Null and Fixnum
     ```
   - Confirms that emulator CLI propagates errors honestly with non-zero exit code without suppressing halts or masking errors.

---

## 2. Logic Chain

1. **Absence of Synthetic Code & Mock Emitters (from Observation 1 & 2)**:
   - Neither the runtime code nor the tests introduce synthetic instruction streams, mock bootloader handlers, or injected prompt strings (`"FEP> "`).
   - The anti-cheating audit suite (`anti_cheating_audit_tests`) passed cleanly, confirming compliance with AGENTS.md § 6.

2. **Authentic Binary Integration & Memory Math (from Observation 1 & 3)**:
   - `LifeSupportManager::compute_rom_base` uses `bus.rom.word_count()`, dynamically sizing the boundary for `solstice-device.prom` (18,464 words).
   - This resolves the PROM boundary clash where the kernel would previously overwrite the tail of Solstice PROM.
   - The reset vector calculation in `cpu.rs` correctly resolves `0x00f88e40` to `0o777507100` without bus byte-swapping, landing precisely on word 17,952 of `IFEP-Kernel`.

3. **Life-Support Handshake Compliance (from Observation 1 & 4)**:
   - `DEVICE_PROM_RESET_REQUEST_COUNT` is mapped to slot 195 (byte offset `0x30c` in `embed.h`).
   - Increments upon `BootReset` and `DevicePROMReset`, and chunk 0/1 data is staged into `FEP_BUFFER_ADDR`.
   - Verified via unit test `test_device_prom_reset_request_count_tracking` and integration test `test_tier3_ux1200_device_prom_reset_request_count_tracking`.

4. **Runtime Integrity (from Observation 4 & 5)**:
   - The CLI does not falsify success when stepping through the uninitialized stack at `0o777507100`, faithfully halting with `NumericTypeException` and exit code 1.
   - All automated unit and integration tests pass 100% across the workspace.

---

## 3. Caveats

1. **Step Target in `test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping`**:
   - In lines 848–854 of `crates/xl1200-emu/tests/e2e_fep_tests.rs`, the test asserts that initial reset PC is `0o777507100` (Solstice entry, word 17,952).
   - It then sets `dbg.cpu.state.pc = Pc::new(Address(0o777553140), Phase::Even)` to step 8 cycles through the UX1200 hardware table (word 36,416 of `IFEP-Kernel`).
   - Stepping directly from `0o777507100` without prior stack initialization encounters `Truncate IMM[0xfe]` with TOS `Null`, raising `NumericTypeException`. This is because compiled function headers require argument setup or entry point resolution (e.g. word 17,955 `EntryRestAccepted`). This is an expected progression target for Milestones 2 and 3, not an integrity violation for Milestone 1.

2. **Verification Command Typo in Worker Handoff**:
   - Worker handoff § 5 lists `cargo run --bin xl1200-emu -- --ux1200 --step-count 10`. The actual argument is `-s` or `--steps`.

3. **Workspace Test Parallelism**:
   - `cargo test --workspace` must be executed with `--test-threads=2` (or lower) on systems with RAM limits to avoid Linux OOM killer (`SIGKILL`), as multiple concurrent tests allocating 8 MegaWords of RAM exceed available memory under default 32-thread parallelism.

---

## 4. Conclusion

## Forensic Audit Report

**Work Product**: Milestone 1 Deliverables (`crates/xl1200-emu/`, `e2e_fep_tests.rs`)  
**Profile**: General Project (with AGENTS.md § 6 Anti-Cheating Invariants)  
**Verdict**: **CLEAN**

### Phase Results
- **Hardcoded Output Detection**: PASS — Zero hardcoded prompt strings or mock outputs.
- **Facade Detection**: PASS — Genuine dynamic ROM calculation, real comm area slot tracking, and genuine binary loading.
- **Pre-populated Artifact Detection**: PASS — No pre-populated log or output files in workspace.
- **Self-Certifying Tests**: PASS — Tests validate against authentic `solstice-device.prom` (18,464 words), `IFEP-Kernel` (49,019 words), and `embed.h` structures.
- **Synthetic Instruction Injection**: PASS — Zero synthetic instructions injected into guest execution.
- **Runtime Integrity & Error Propagation**: PASS — Errors are honestly propagated without suppression.
- **Workspace Test Execution**: PASS — 100% tests passing (`cargo test --workspace -- --test-threads=2`).

The work product fully satisfies all architectural and forensic integrity standards for Milestone 1.

---

## 5. Verification Method

To independently reproduce this audit:

```bash
# 1. Run all e2e FEP tests:
nix develop --command cargo test --test e2e_fep_tests

# 2. Run anti-cheating audit suite:
nix develop --command cargo test --test anti_cheating_audit_tests

# 3. Run full workspace test suite (using --test-threads=2 to avoid parallel 8MW OOM):
nix develop --command cargo test --workspace -- --test-threads=2

# 4. Verify honest CLI error reporting on uninitialized stack:
nix develop --command cargo run --bin xl1200-emu -- --ux1200 -s 10 -t --no-gui
```

### Invalidation Conditions
- Any occurrence of synthetic instruction streams in platform verification paths.
- Injection of fake prompt strings (`"FEP> "`) to satisfy test assertions.
- Regressions in `e2e_fep_tests` or workspace test suites.
