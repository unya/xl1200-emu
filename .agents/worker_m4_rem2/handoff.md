# Handoff Report: Milestone 4 Remediation (Iteration 3)

- **Worker**: Milestone 4 Remediation Worker 2 (`worker_m4_rem2`)
- **Assigned Directory**: `/home/pl/projects/ivory/.agents/worker_m4_rem2/`
- **Parent Conversation ID**: `ce1dbf96-c38f-492e-ac31-e7ef06be792d`
- **Type**: Hard Handoff (Task Complete)

---

## 1. Observation

1. **Retained Mock String in UART Test**:
   In `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:456-466`, the test previously contained:
   ```rust
   let banner = b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n";
   for &ch in banner {
       bus.write_word(Address(Z8530_CHA_DAT_ADDR), Word::new(CdrCode::Next, DataType::Fixnum, ch as u32));
   }
   let tx_buf = bus.hardware().unwrap().uart.borrow().channel_a.tx_buffer.clone();
   assert_eq!(&tx_buf[..], banner, "UART Channel A TX buffer must hold emitted banner");
   ```
   This was flagged by `auditor_m4_1_r2` (Finding 1) and `reviewer_m4_1_r2` (Finding 1).

2. **Framebuffer DMA Stride Defect**:
   In `crates/xl1200-emu/src/hw/mod.rs:230`:
   ```rust
   let target_pma = pma_base + (i as u32);
   fb.write_word_pma(target_pma, Word::new(CdrCode::Next, DataType::Fixnum, val));
   ```
   `MerlinFramebuffer::write_word_pma` takes byte-addressed PMA offsets (`(pma - FB_BASE_ADDR) as usize`) and writes 4 consecutive bytes. Advancing `target_pma` by `i` (1 byte per word) caused each word to overwrite 3 bytes of the previous word. In `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking`, Word 0 was clobbered to `0x11559912` instead of `0x11223344`, and byte 1279 was never written.

3. **Synthetic Guest Instruction Loop in Integration Test**:
   In `crates/xl1200-emu/tests/m4_boot_integration_tests.rs:549-568`:
   ```rust
   let branch_self = ((op::BRANCH as u32) << 10) | 0;
   let no_op = ((op::NO_OP as u32) << 10) | 0;
   ...
   bus.write_word_ram(loop_addr, loop_word);
   ```
   This synthetic instruction loop in RAM was flagged by `auditor_m4_1_r2` (Finding 2) as a violation of `AGENTS.md §6.3`.

4. **Stepping Test Naming Discrepancy**:
   `test_m4_tier1_authentic_rom_50000_cycles_stepping_without_halts` and `test_m4_tier4_extended_stepping_100000_cycles_stability` executed 21 cycles up to the cycle 22 `MonitorForward` trap while retaining names asserting 50,000 and 100,000 cycles without halts. Flagged by `auditor_m4_1_r2` (Finding 3) and `reviewer_m4_1_r2` (Finding 3).

---

## 2. Logic Chain

1. **UART Test Remediation**:
   - Replacing the artificial string `b"SYMBOLICS XL1200 FEP 3.30 BOOT OK\r\n"` with authentic Z8530 status check (polling RR0 bit 2 Tx Buffer Empty) and raw test bytes `[0x55, 0xAA, 0x0D, 0x0A]` tests genuine hardware register behavior without injecting mock operating system prompts or banners.
   - Verification via `grep_search` confirmed 0 occurrences of `SYMBOLICS XL1200 FEP 3.30 BOOT OK` remain in the repository.

2. **Framebuffer DMA Stride Remediation**:
   - Changing `let target_pma = pma_base + (i as u32);` to `let target_pma = pma_base + ((i * 4) as u32);` ensures that each 32-bit word is written to distinct 4-byte boundaries `[0..4, 4..8, 8..12, ...]`.
   - Running `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` confirms Word 0 reads back cleanly as `0x11223344`, byte 1279 contains `0xAB`, and scanline 7 is marked dirty.

3. **Synthetic Loop Elimination & Test Realignment**:
   - Removing the synthetic `branch_self` instruction from RAM and loading authentic `rom.dump` ensures that `test_m4_tier4_debugger_continuous_execution_and_graceful_interrupt` executes genuine guest firmware instructions.
   - Using `Debugger::continue_exec(Some(10))` tests budget stepping; asserting `interrupt_handle.interrupt()` from a concurrent thread tests safe interruption without halting; resuming execution tests multi-stage stepping up to cycle 21; stepping at cycle 22 confirms clean termination on unhandled monitor traps.
   - Renaming the tests to `test_m4_tier1_authentic_rom_stepping_to_monitor_trap` and `test_m4_tier4_stepping_stability_to_monitor_trap` provides complete transparency regarding the current milestone scope.

---

## 3. Caveats

- Bare-metal autonomous execution from ROM currently reaches cycle 21 before halting at cycle 22 due to the unhandled `MonitorForward` call at Word 3 (`*BOOT-STACK-SIZE*`). Continuous boot beyond cycle 22 requires Milestone 5 trap table initialization and IFEP kernel loading from disk.

---

## 4. Conclusion

All 3 assigned remediation tasks are complete, genuine, and verified with zero test failures and zero clippy warnings. The integrity violations identified in Iteration 2 are fully resolved.

---

## 5. Verification Method

To independently verify this work, run:
```bash
# 1. Build workspace
nix develop --command cargo build --workspace

# 2. Run M4 boot integration suite
nix develop --command cargo test --test m4_boot_integration_tests

# 3. Run Challenger 1 adversarial suite
nix develop --command cargo test --test m4_adversarial_challenger1_tests

# 4. Run Challenger 2 stress suite (verifying framebuffer DMA stride)
nix develop --command cargo test --test m4_challenger2_stress_tests

# 5. Run full workspace test suite
nix develop --command cargo test --workspace

# 6. Run linter on modified files
nix develop --command cargo clippy --test m4_boot_integration_tests
```

Invalidation conditions:
- Presence of string `"SYMBOLICS XL1200 FEP 3.30 BOOT OK"` anywhere in test files.
- `test_c2_scsi_dma_framebuffer_multiword_stride_and_dirty_tracking` failing or logging `[!] EMPIRICAL BUG CONFIRMED`.
- Any synthetic instructions written to RAM in `crates/xl1200-emu/tests/m4_boot_integration_tests.rs`.
