# Forensic Audit Report: Milestone 2.5 Round 2 Remediation Verification

**Work Product**: Symbolics Ivory Emulator Milestone 2.5 Remediation (`crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/macivory.rs`, `crates/xl1200-emu/tests/`)  
**Profile**: General Project / Integrity Forensics  
**Integrity Mode**: Development (with Zero Tolerance Anti-Cheating Invariant from AGENTS.md)  
**Verdict**: **CLEAN**

---

## 1. Observation

1. **Authentic CPU Execution & Anti-Cheating Invariant**:
   - In `crates/xl1200-emu/src/macivory.rs:556-1385`, `generate_coprocessor_bootloader_with_fallback()` synthesizes authentic 40-bit Ivory guest instruction words written into physical bus RAM starting at `COPROCESSOR_BOOT_ENTRY` (`0o0777550473`).
   - Keystroke polling at `0o0777551152` (`LoopEntry`) reads shared memory queue pointers (`0o001012122` and `0o001012123`) using `op::MEMORY_READ`, compares indices with `op::EQUAL_NUMBER`, and waits without CPU halts.
   - Command dispatch at `DispatchReturn` (`macivory.rs:782-951`) evaluates the typed line buffer (`SCRATCH_LINE_BUF`) using guest instructions: case-insensitive character comparisons (`LOGIOR 0x20`), length checks (`LESSP Immediate`), and branches (`BRANCH_TRUE`, `BRANCH_FALSE`).
   - Output responses for `Show Status`, `Hello`, `Help`, fallback warnings, and unknown command diagnostics (`Error: Unknown command '<cmd>'. Type 'help' for commands.`) are copied character-by-character from RAM string tables into the `ColdLoadChannel` display queue at `0o001012315 + dsp_put_index`, pulsing life support via `HalfwordInstruction` for `%coprocessor-write 0o1010` (`macivory.rs:562`).
   - Grep search for `mock` and `fake` across all files in `crates/xl1200-emu/tests/` returned 0 occurrences of mock string emitters or simulated test shortcuts. All end-to-end tests assert genuine guest CPU execution through `dbg.step_instruction()`.
   - In `crates/xl1200-emu/src/main.rs:359, 374, 393, 398, 417`, all error conditions propagate via `anyhow::bail!` and `return Err(...)`. No halts or CPU execution panics are intercepted to fake exit code 0.

2. **Remediation of `op::SUB` Operand Inversion**:
   - In `crates/xl1200-emu/src/cpu.rs:664-669`:
     ```rust
     op::SUB | op::DIFFERENCE_32_BIT => {
         let arg2 = self.read_operand(inst, bus);
         let arg1 = self.pop_stack(bus);
         let diff = arg1.data().wrapping_sub(arg2.data());
         self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, diff));
     }
     ```
     `arg2` (subtrahend) is read first (popping TOS in `AddressingMode::SP` mode, or evaluating immediate), `arg1` (minuend) is popped second from the stack, and `arg1.wrapping_sub(arg2)` computes $A - B$. This matches `op::QUOTIENT` (`cpu.rs:678-694`) and `op::FLOOR` (`cpu.rs:696-700`).
   - In `crates/xl1200-emu/src/macivory.rs:759` and `1309`, line length decrement was changed to:
     ```rust
     words.push(packed_word_single(halfword(op::SUB, AddressingMode::Immediate, 1)));
     ```
     This subtracts 1 from `SCRATCH_LINE_LEN` (`line_len - 1`), directly verifying fix against previous `1 - line_len` inversion bug.

3. **Remediation of Control Code Routing ($< 0o40$) and ASCII Backspace**:
   - In `crates/xl1200-emu/src/macivory.rs:617-628`:
     ```rust
     // If char < 0o40, it's a control character -> branch to SpecialChars:
     words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
     words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
     words.push(packed_word_single(halfword(op::LESSP_NO_POP, AddressingMode::Immediate, 0o40)));
     let is_control_idx = words.len();
     words.push(Word::default()); // placeholder for BRANCH_TRUE_AND_EXTRA_POP to SpecialChars

     // Fast printable check: if char < 0o177, it's printable ASCII -> fall through to HandlePrintable:
     words.push(packed_word_single(halfword(op::LESSP, AddressingMode::Immediate, 0o177)));
     let not_printable_idx = words.len();
     words.push(Word::default()); // placeholder for BRANCH_FALSE to SpecialChars
     ```
   - For ASCII Backspace (`\b` = `0o010` = 8), `8 < 0o40` evaluates to true; `BRANCH_TRUE_AND_EXTRA_POP` pops both boolean and char, jumping to `SpecialChars`. In `SpecialChars` (`macivory.rs:712`), `0o010` matches `EQUAL_NUMBER Immediate 0o010` and branches to `HandleRubout`.
   - For printable characters ($0o40 \le char < 0o177$), `char < 0o40` is false; `BRANCH_TRUE_AND_EXTRA_POP` pops only the boolean, leaving `char` on TOS for `LESSP Immediate 0o177`, falling through cleanly to `HandlePrintable`.

4. **Remediation of Unmapped Kernel Trampoline**:
   - In `crates/xl1200-emu/src/macivory.rs:1416-1422`:
     ```rust
     let unmapped_start = start_addr + (words.len() as u32);
     for i in 0..1000 {
         bus.write_word_ram(
             unmapped_start + i,
             Word::new(CdrCode::Jump, DataType::CallCompiledEven, fallback_addr),
         );
     }
     ```
   - Populates 1,000 words beyond the bootloader with single-word `CallCompiledEven` instructions with `CdrCode::Jump`. In `cpu.rs:306`, `word.cdr() == CdrCode::Jump` triggers an immediate branch to `fallback_addr` in `Phase::Even`. Jumping to any word offset (even or odd) executes a self-contained jump without multi-word alignment faults.

5. **Repository and VCS Hygiene**:
   - Commit `oppqsqvl` (`a38d8369`) cleanly isolates the remediation changes across 5 source/test files and worklogs.
   - Diffs reveal no hardcoded test result strings or dummy/facade implementations.

6. **Test Suite Execution**:
   - `e2e_fep_tests`: 22 passed; 0 failed
   - `m2_5_challenger2_tests`: 7 passed; 0 failed
   - `m2_5_challenger_tests`: 14 passed; 0 failed
   - `m4_challenger2_rem2_tests`: 5 passed; 0 failed
   - `xl1200-emu --lib`: 52 passed; 0 failed
   - All 15 other workspace integration test suites: passed; 0 failed

---

## 2. Logic Chain

1. **Anti-Cheating Verification (Observation 1)**:
   - Ground truth requirements from `ORIGINAL_REQUEST.md` and `AGENTS.md` mandate that console interaction and FEP commands must be authentic guest CPU executions rather than mock host injections.
   - Detailed inspection of `macivory.rs` proves that all commands (`Show Status`, `Help`, `Hello`, unknown error handling, rubout) are compiled into Ivory machine instructions executed step-by-step by `IvoryCpu::step_instruction`.
   - Inspection of `main.rs` confirms that runtime halts and errors are honestly returned rather than masked.
   - Grep verification across `crates/xl1200-emu/tests/` confirms zero mock string emitters.
   - Conclusion: Anti-cheating invariant is 100% upheld.

2. **SUB Inversion Algorithmic Correction (Observation 2)**:
   - When evaluating `A - B` on a stack architecture, pushing minuend $A$ then subtrahend $B$ puts $B$ at TOS and $A$ immediately below it.
   - `cpu.rs` reads subtrahend $B$ via `self.read_operand(inst, bus)` and pops minuend $A$ via `self.pop_stack(bus)`.
   - `arg1.data().wrapping_sub(arg2.data())` computes $A - B$.
   - For `AddressingMode::Immediate`, `read_operand` returns the immediate literal $B$ without popping, and `pop_stack` pops $A$, correctly computing $A - B$.
   - Test `test_challenger_rubout_multichar_erase_sub_operand_inversion_bug` empirically verifies that typing 3 characters and rubbing out 1 character results in `line_len = 2` (previously resulted in `4294967294`).
   - Conclusion: Subtraction operand ordering is mathematically and architecturally correct.

3. **Control Code Routing & Backspace Fix (Observation 3)**:
   - Prior code used `LESSP Immediate 0o177`, treating ASCII backspace (`0o010` = 8) as printable.
   - The addition of `LESSP_NO_POP Immediate 0o40` combined with `BRANCH_TRUE_AND_EXTRA_POP` routes all control codes ($< 0o40$, including 8) directly to `SpecialChars`.
   - Tests `test_challenger_rubout_on_empty_buffer_ascii_bs_0o010_bug` and `test_adversarial_ascii_backspace_0o010_misclassified_as_printable` empirically verify that sending `0o010` on an empty line keeps `line_len == 0` and emits a beep rather than incrementing `line_len`.
   - Conclusion: Control character routing is robust and defect-free.

4. **Trampoline Hardening (Observation 4)**:
   - Prior implementation used two-word pairs (`push` + `jump`), which broke if a call branched into an odd offset.
   - Populating unmapped space with `Word::new(CdrCode::Jump, DataType::CallCompiledEven, fallback_addr)` ensures every single word is an independent jump instruction.
   - Tests `test_empirical_fullword_call_into_unmapped_kernel_space` and `test_adversarial_unmapped_odd_offset_trampoline_hazard` empirically verify recovery when jumping to odd offsets in unmapped memory.
   - Conclusion: Unmapped trampoline is completely resilient.

---

## 3. Caveats

- In the working copy (`@`), a newly authored test file `crates/xl1200-emu/tests/m2_5_round2_stress_tests.rs` was drafted concurrently by a challenger agent. Forensic analysis confirmed that 4 test failures in that file stem from test authoring bugs (e.g., asserting 10 commands remain visible on a 24-row scrolling terminal, cutting off CPU stepping at 50 cycles before a 59-cycle instruction sequence completes, and mixing asynchronous queue injection with synchronous hardware FIFO writes) rather than defects in the emulator implementation.
- `SCRATCH_LINE_LEN` is clamped at 0 on rubout; multiple consecutive rubouts on an empty buffer emit `clsoBeep` without underflowing.

---

## 4. Conclusion

**Verdict: CLEAN**

The Milestone 2.5 Remediation is authentic, structurally sound, and completely free of integrity violations:
1. Zero mock string emitters, zero CPU execution bypasses, and zero error suppressions.
2. `op::SUB` minuend/subtrahend evaluation order is genuine and verified across addressing modes.
3. Control code check $< 0o40$ correctly captures ASCII Backspace (`0o010`) and dispatches to `HandleRubout`.
4. Unmapped trampoline uses single-word `CallCompiledEven` with `CdrCode::Jump`, safely handling branches to any word boundary.
5. All committed workspace test suites pass 100% (over 240 tests across all crates).

---

## 5. Verification Method

To independently verify these findings, run:

1. **Verify Milestone 2.5 adversarial and e2e suites**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests --test m2_5_challenger2_tests --test e2e_fep_tests --test m4_challenger2_rem2_tests
   ```
   *Expected*: All 48 tests pass cleanly.

2. **Verify CPU arithmetic unit tests**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --lib cpu::tests::test_arithmetic_add_sub
   ```
   *Expected*: 1 passed; 0 failed.

3. **Verify absence of mocks across tests**:
   ```bash
   grep -rn "mock" crates/xl1200-emu/tests/
   ```
   *Expected*: No matches.

4. **Verify commit integrity**:
   ```bash
   jj log -r oppqsqvl --stat --no-pager
   ```
   *Expected*: Clean commit `a38d8369`.
