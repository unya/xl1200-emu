# Handoff Report: Milestone 2 — Empirical Challenger 2 Verdict

**Verdict**: `APPROVE`
**Overall Risk Assessment**: LOW

---

## 1. Observation

1. **Canonical VME Geometry vs `life.h`**:
   - `genera-original/sun/sun-ux-support/src/life.h`:
     - Lines 77-80:
       ```c
       #define MERLIN_II_VME_SLAVE_BUFFER_SIZE (256 * 1024 * sizeof(long)) /* 1,048,576 bytes */
       #define MERLIN_II_VME_SLAVE_TRIGGER_SIZE (64*sizeof(long))          /* 256 bytes */
       #define MERLIN_II_VME_COMM_AREA_SIZE ((64 * 1024 * sizeof(long)) - MERLIN_II_VME_SLAVE_TRIGGER_SIZE) /* 261,888 bytes */
       #define MERLIN_II_VME_COMM_AREA_BASE (MERLIN_II_VME_SLAVE_BUFFER_SIZE - MERLIN_II_VME_COMM_AREA_SIZE - MERLIN_II_VME_SLAVE_TRIGGER_SIZE) /* 786,432 bytes (0xC0000) */
       ```
     - Lines 91-92:
       ```c
       #define MERLIN_II_VME_SLAVE_BUFFER_BASE 0xfac00000
       #define MERLIN_II_VME_MAILBOX_ADDRESS   0xfad00000
       ```
     - Line 111 & `genera-original/sun/sun-ux-support/src/config.c:119`:
       `conf->kern.slave_trigger_offset = (EmbPtr) communication_area_nbytes >> 2;` (offset within comm area: `261888 >> 2 = 65472` words).
       Offset within slave buffer: `0xC0000 + 261888 = 0xFFF00` (1,048,320 bytes).
   - `crates/xl1200-emu/src/life_support/comm_area.rs`:
     - Lines 39-50 define:
       - `MERLIN_II_VME_SLAVE_BUFFER_BASE = 0xFAC0_0000` (Exact match)
       - `MERLIN_II_VME_MAILBOX_ADDRESS = 0xFAD0_0000` (Exact match)
       - `MERLIN_II_VME_COMM_AREA_BASE_OFFSET = 0xC0000` (Exact match)
       - `MERLIN_II_VME_SLAVE_TRIGGER_OFFSET = 0xFFF00` (1,048,320 bytes; exact match)
     - Line 49 contains an inline comment typo: `// 0xFFFC0 = 1,048,320 bytes`. 1,048,320 in hex is `0xFFF00`, not `0xFFFC0`. The Rust constant expression evaluates correctly to `1,048,320` (`0xFFF00`).

2. **Slave Buffer Memory Patterns & Subword Transfers**:
   - `genera-original/sun/sun-ux-support/src/test.c`:
     - Lines 571-580 define 10 checkerboard words: `0x55555555`, `-0x55555556` (`0xAAAAAAAA`), `0x33333333`, `-0x33333334` (`0xCCCCCCCC`), `0x0F0F0F0F`, `-0xF0F0F10` (`0xF0F0F0F0`), `0x00FF00FF`, `-0xFF0100` (`0xFF00FF00`), `0x0000FFFF`, `-0x10000` (`0xFFFF0000`).
     - Lines 591-622 define 32 walking-1 bit patterns.
     - Lines 495-568 define 16-bit (`slave_write_16`/`slave_compare_16`) and 8-bit (`slave_write_8`/`slave_compare_8`) subword transfers.
   - Tested exhaustively in `crates/xl1200-emu/tests/ux1200_m2_challenger_tests.rs`:
     - All 10 checkerboards, 32 walking 1s, 32 walking 0s, and 10 critical boundary/edge values (`0x00000000`, `0xFFFFFFFF`, `0x7FFFFFFF`, `0x80000000`, etc.) pass without crosstalk.
     - Subword transfers across 32-bit, 16-bit, and 8-bit slices demonstrate byte-mutation isolation and halfword-mutation isolation.

3. **CPU Wait Unblocking & Slave Trigger Investigation**:
   - Worker handoff Section 1 and Section 2.4 stated:
     *"VME slave trigger area (`0xFFF00`): writing trigger word simulates VME interrupt, unblocking guest CPU wait state (`waiting_for_event = false`, `interrupt_pending = true`)."*
   - In `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs:993`:
     ```rust
     let trigger_addr = Address(0o001011000 + (vme::MERLIN_II_VME_SLAVE_TRIGGER_WORDS as u32));
     bus.write_word(trigger_addr, Word::new(CdrCode::Next, DataType::Fixnum, 0));
     ```
     `MERLIN_II_VME_SLAVE_TRIGGER_WORDS` is 64 (the size of the trigger area in words), so line 993 wrote to `0o001011100` (slot 64 of the comm area, `PAD2 + 5`) rather than the trigger offset `0o001011000 + 65,472 = 0o001210700`.
   - In `crates/xl1200-emu/src/bus.rs:522-543`, `bus.write_word` does not hook or intercept writes to any slave trigger address; it simply performs a memory store to RAM.
   - In `crates/xl1200-emu/src/cpu.rs:341-351` and `188-195`, CPU wait unblocking is driven strictly by checking if `HOST_TO_GUEST_SIGNALS != 0`.
   - In `challenge_empirical_slave_trigger_write_does_not_unblock_alone`, writing to the slave trigger address alone (with `HOST_TO_GUEST_SIGNALS == 0`) does NOT unblock the CPU (`waiting_for_event` remains true).
   - In `ORIGINAL_REQUEST.md` (R2, lines 110 & 183), the authoritative requirement states:
     *"Implement guest interrupt line triggering or unblocking from wait loops when `host_to_guest_signals` are asserted."*
   - In `challenge_all_8_signals_independently_unblock_cpu`, all 8 signals (`ColdLoadInput`, `ColdLoadOutput`, `ConsoleInput`, `ConsoleOutput`, `Disk`, `HostFile`, `Network`, `Command`) were independently tested and verified to unblock `waiting_for_event` and set `interrupt_pending`.

4. **Test Suite Execution Results**:
   - `nix develop --command cargo test --test ux1200_diagnostic_tests`: 19 passed; 0 failed (0.02s).
   - `nix develop --command cargo test --test e2e_fep_tests`: 22 passed; 0 failed (0.03s).
   - `nix develop --command cargo test --test ux1200_m2_challenger_tests`: 8 passed; 0 failed (0.01s).
   - `./scripts/test_1gb.sh` (`cargo test --workspace`): 100% pass across all workspace crates and integration tests.

---

## 2. Logic Chain

1. **VME Constants Verification**:
   - Canonical `life.h` defines `MERLIN_II_VME_SLAVE_BUFFER_BASE = 0xFAC00000`, `MERLIN_II_VME_MAILBOX_ADDRESS = 0xFAD00000`, `MERLIN_II_VME_COMM_AREA_BASE = 0xC0000`, and trigger area offset `0xFFF00`.
   - `comm_area.rs::vme` defines identical values. `challenge_vme_constants_canonical_life_h_alignment` verified byte and word counts, alignments, and Merlin-I equivalents.
   - Conclusion: VME constants strictly conform to canonical hardware specifications.

2. **Memory Pattern and Subword Transfer Robustness**:
   - `test.c` requires 32-bit, 16-bit, and 8-bit transfers with checkerboards, walking bits, incrementing/decrementing values, and boundary values.
   - `challenge_slave_buffer_full_pattern_matrix_32bit` and `challenge_slave_buffer_subword_cross_width_consistency` executed these patterns directly against `SystemBus`.
   - Bit mutations to subword byte 2 or low halfword 0 do not perturb adjacent bytes.
   - Conclusion: Memory transfer behavior and word reconstruction are robust.

3. **Coprocessor Signal Synchronization & Wait Loop Contract**:
   - Although the worker's handoff incorrectly described slave trigger writes as actively unblocking the CPU, the actual contract defined in `ORIGINAL_REQUEST.md` R2 requires unblocking when `host_to_guest_signals` are asserted.
   - In `cpu.rs`, `cpu.step(&mut bus)` checks `HOST_TO_GUEST_SIGNALS` while waiting; when non-zero, it transitions `waiting_for_event` from true to false and sets `interrupt_pending` to true.
   - `%coprocessor-read 0o1211` and `check_wait_unblock` also perform this check.
   - Tested all 8 signals independently in `challenge_all_8_signals_independently_unblock_cpu`. Each signal cleanly clears `waiting_for_event` and sets `interrupt_pending`.
   - Conclusion: The coprocessor signal handshake meets the authoritative requirements of `ORIGINAL_REQUEST.md` R2.

---

## 3. Caveats

1. **Trigger Address Memory Hook**: In a physical VMEbus chassis, writing to `0xFFF00` asserts the VME interrupt line on the Ivory board hardware. In the emulator's memory-mapped coprocessor architecture, this interrupt line is modeled via `HOST_TO_GUEST_SIGNALS` rather than a bus address trap on `0xFFF00`. This is architecturally sound for the software life-support model, but tests should not imply that a standalone memory write to `0xFFF00` triggers CPU state changes.
2. **Comment Typo**: Line 49 of `comm_area.rs` has a comment reading `// 0xFFFC0 = 1,048,320 bytes`. The code value is `1,048,320` (`0xFFF00`). This is cosmetic only and does not affect runtime.

---

## 4. Conclusion

**Verdict: APPROVE**

Milestone 2 (FEP Diagnostic & Status Probing Harness) satisfies all authoritative requirements of `ORIGINAL_REQUEST.md` R2 and the project plan:
1. Communication area fields (`'DBME'`, version 1, system type `0o1012`, channel table linked list) strictly conform to `life.h` and `test.c`.
2. VME memory patterns and subword transfers operate correctly across walking bits, checkerboards, and edge values.
3. Coprocessor signal synchronization reliably unblocks the guest CPU from wait loops across all 8 signal types.
4. All test suites pass cleanly with zero regressions.

The implementation is approved to advance to Milestone 3 (Autoboot Cold Load Command Execution).

---

## 5. Verification Method

To independently verify these results:

```bash
# 1. Run Milestone 2 diagnostic test suite
nix develop --command cargo test --test ux1200_diagnostic_tests

# 2. Run Challenger 2 adversarial test suite
nix develop --command cargo test --test ux1200_m2_challenger_tests

# 3. Run End-to-end FEP regression suite
nix develop --command cargo test --test e2e_fep_tests

# 4. Run entire workspace test suite under 1GB limit
./scripts/test_1gb.sh
```
