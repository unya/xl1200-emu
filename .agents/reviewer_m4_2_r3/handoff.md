# Handoff Report: Milestone 4 Final Review 2 (Iteration 3)

- **Reviewer**: Milestone 4 Final Reviewer 2 (`reviewer_m4_2_r3`)
- **Assigned Directory**: `/home/pl/projects/ivory/.agents/reviewer_m4_2_r3/`
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`
- **Type**: Hard Handoff (Task Complete)
- **Verdict**: **APPROVE**

---

## 1. Observation

1. **Eradication of Mock String**:
   - `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:448-493`: The fake banner string `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` was replaced with authentic Z8530 SCC status register polling (`assert_ne!(rr0_word.data() & 0x04, 0)` for Tx Buffer Empty and `assert_eq!(rr0_word.data() & 0x01, 0)` for Rx Character Available) and raw test byte transmission (`[0x55, 0xAA, 0x0D, 0x0A]`).
   - `grep_search` confirmed 0 occurrences of `"SYMBOLICS XL1200 FEP 3.30 BOOT OK"` across the entire repository.

2. **Framebuffer DMA Stride Remediation**:
   - `crates/xl1200-emu/src/hw/mod.rs:230`: `target_pma` calculation was corrected from `pma_base + (i as u32)` to `pma_base + ((i * 4) as u32)`.
   - In `crates/xl1200-emu/tests/m4_challenger2_stress_tests.rs:165-215`, `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` verifies a 1,280-byte (320-word) DMA transfer into video memory. Word 0 reads back as `0x11223344` (unclobbered), byte 1279 contains `0xAB`, and scanline 7 is marked dirty.

3. **Synthetic Test Loop Replaced with Authentic Execution**:
   - `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:576-640`: The hand-assembled synthetic branch loop (`op::BRANCH` written to RAM at `Address(0o00005000)`) was completely eliminated.
   - `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt` now runs authentic FEP 3.30 PROM (`ivory-fep-roms/fep330/rom.dump`), testing 10-cycle budget stepping, concurrent interruption via `InterruptHandle` on a background thread, resumption through cycle 21, and clean halting at cycle 22 on the unhandled monitor trap.
   - Stepping tests were honestly realigned: `test_m4_tier1_authentic_rom_stepping_to_monitor_trap` and `test_m4_tier4_stepping_stability_to_monitor_trap`.

4. **CLI Arguments in `crates/xl1200-emu/src/main.rs`**:
   - Lines 12-108: `machine`, `disk`, `debug_switch`, `serial`, `rom`, `kernel`, `max_cycles`, etc., are defined using `clap::Parser`.
   - Lines 218-255: Standalone execution properly routes `debug_switch` to `hw.domino.borrow_mut().console.debug_switch`, `serial` backend to `hw.uart.borrow_mut().channel_a.set_backend()`, and `disk` to `hw.attach_disk()`.
   - Verified via CLI run: `cargo run --bin xl1200-emu -- --machine xl1200 -s 21 -t` stepped 21 authentic cycles cleanly.

5. **Hardware Interconnection in `crates/xl1200-emu/src/hw/` & `bus.rs`**:
   - `HardwareManager::is_hardware_address` and `read_word`/`write_word` properly prioritize discrete peripheral registers (`0x00884001`, `0x00880600`, `0x0088a0e8`, `0x0088ff86`, `0x00880036`, `0x0088c0e8`, `0x00880020`, `0x00880200`..=`0x00880203`, `0x0a000000`) before falling through to `MerlinFramebuffer::contains_pma`.
   - `SystemBus::fetch_instruction_word` rejects instruction fetches from hardware register space with bus fault error.

6. **Automated Verification Execution**:
   - `cargo build --workspace`: Clean build (0 errors, 0 warnings).
   - `cargo test --test m4_boot_integration_tests`: 11 passed, 0 failed.
   - `cargo test --test m4_challenger2_stress_tests`: 26 passed, 0 failed.
   - `cargo test --test m4_adversarial_challenger1_tests`: 17 passed, 0 failed.
   - `cargo test --test e2e_fep_tests`: 19 passed, 0 failed.
   - `cargo test -p ivory-disk`: 54 passed, 0 failed.
   - `cargo test --workspace`: 430+ passed, 0 failed across all workspace crates.

---

## 2. Logic Chain

1. **Integrity Invariant Fulfillment**:
   - The primary blockers from Iteration 2 were: (a) hardcoded mock banner in UART test, (b) synthetic instruction loop written to RAM in an integration test, and (c) framebuffer DMA stride overwriting memory.
   - Observations 1, 2, and 3 confirm that all three issues have been completely fixed using genuine hardware register emulation and authentic ROM execution.
   - There are zero synthetic instruction streams in `m4_boot_integration_tests.rs` and zero mock string tables.

2. **Interface Contracts & Architecture**:
   - The virtual disk format contracts (`SECTOR_BYTES = 1280`, `"LABL"`, `"FEPF"`) match between `ivory-disk` and `xl1200-emu::hw::scsi_wd33c93`.
   - The Western Digital WD33C93A SCSI controller, Merlin ESDI clean stub, Merlin I-Bus CSR, 1280x1024 1-bit video framebuffer, Z8530 SCC UART, and Domino 8032 microcontroller are properly integrated and tested.

3. **Regression Avoidance**:
   - All workspace tests pass without failure, confirming no regressions in coprocessor mode (MacIvory / UX1200), disk tooling, or standalone hardware emulation.

---

## 3. Caveats

- Bare-metal autonomous execution from ROM currently reaches cycle 21 before halting at cycle 22 due to the unhandled `MonitorForward` call at Word 3 (`*BOOT-STACK-SIZE*`). This behavior is architecturally authentic to physical Ivory hardware prior to sequencer trap table dispatch. Booting continuously into `IFEP-Kernel` from disk is the defined scope for Milestone 5.

---

## 4. Conclusion

**Verdict: APPROVE**

Milestone 4 remediation meets all architectural requirements, interface contracts, and anti-cheating guidelines in `AGENTS.md §6`. The implementation and test suites are honest, robust, and verified without regressions.

---

## 5. Verification Method

To independently reproduce this verification:

```bash
# 1. Build workspace
nix develop --command cargo build --workspace

# 2. Run M4 boot integration tests
nix develop --command cargo test --test m4_boot_integration_tests

# 3. Run Challenger 2 stress tests (validates framebuffer DMA stride)
nix develop --command cargo test --test m4_challenger2_stress_tests

# 4. Run Challenger 1 adversarial tests
nix develop --command cargo test --test m4_adversarial_challenger1_tests

# 5. Run full workspace test suite
nix develop --command cargo test --workspace

# 6. Verify standalone CLI execution
nix develop --command cargo run --bin xl1200-emu -- --machine xl1200 -s 21 -t
```

Invalidation conditions:
- Any occurrence of `"SYMBOLICS XL1200 FEP 3.30 BOOT OK"` in the repository.
- Any synthetic instructions written to RAM in `m4_boot_integration_tests.rs`.
- `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` failing or logging `[!] EMPIRICAL BUG CONFIRMED`.
