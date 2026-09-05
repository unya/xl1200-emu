# Empirical Challenger 2 Handoff Report: Milestone 2.5 Verification & Stress Analysis

- **Agent**: Empirical Challenger 2 (`critic`, `specialist`)
- **Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_5_2/`
- **Recipient**: Parent Orchestrator (`21e1df90-4b98-4fb9-8a47-3eed6d1f3a73`)
- **Verdict**: **REJECT** (Milestone blocked on 5 failing workspace tests and 2 confirmed vulnerabilities)

---

## 1. Observation

### 1.1 CLI End-to-End Execution (All Passed)
The 4 specified CLI commands were executed directly on the host system:
1. `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui`:
   - Exited with code 0 (cycle count: 7792).
   - Produced authentic guest-rendered output:
     ```text
     Machine Status: Running (Coprocessor Mode)
     Processor: Symbolics Ivory Rev 3 (MacIvory Model 3)
     Memory: 16 MB
     PC: 0o0777550500 [Even] (IFEP-Kernel)
     Sequencer Status: OK, No Error
     FEP>
     ```
2. `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 --no-gui`:
   - Exited with code 0 (cycle count: 39152).
   - Listed all 16 resident FEP commands and re-emitted prompt `FEP> `.
3. `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Hello" -s 1000 --no-gui`:
   - Exited with code 0 (cycle count: 10795).
   - Displayed `Loading hello.boot from FEP0:>hello.boot...`, network configuration, and `FEP> `.
4. `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "invalid_test_cmd" -s 1000 --no-gui`:
   - Exited with code 0 (cycle count: 4024).
   - Displayed `Error: Unknown command 'invalid_test_cmd'. Type 'help' for commands.` and `FEP> `.

### 1.2 Deep Stepping & Stack Invariance (Passed in Challenger Harness)
- Executed `test_empirical_deep_stepping_5000_cycles_stack_invariance` in `crates/xl1200-emu/tests/m2_5_challenger2_tests.rs`.
- Over 5,000 cycles in Coprocessor Mode:
  - Polling loop header `Address(0o0777551152)` was visited > 100 times.
  - At every single loop header visit: `SP == 0o20000`, `FP == 0o20000`, `LP == 0o20000`.
  - Temporary intra-loop stack evaluation is strictly bounded to `0o20000..=0o20002` (temporary 2-word stack evaluation for comparison).
  - CPU remained `Running` (not halted), prompt `FEP> ` remained live on terminal grid.

### 1.3 Graceful Subroutine Fallback Resilience (Passed in Challenger Harness)
- Executed `test_empirical_graceful_fallback_unmapped_direct_jump`:
  - Jumped to unmapped kernel space at offsets `0, 2, 10, 50, 100, 150, 198` with dirtied stack registers (`SP = 0o000045670`, `FP = 0o000045600`, `LP = 0o000045620`).
  - In all cases, `[FEP Warning: Unsupported command or kernel subroutine]` was emitted, stack frame registers reset to `0o000100000` (`SP == 0o000100000`, `FP == 0o000100000`, `LP == 0o000100000`), `FEP> ` prompt was restored, and CPU remained `Running`.
- Executed `test_empirical_graceful_fallback_unsupported_resident_commands`:
  - Commands `Boot`, `Reset`, `Scan`, `Set`, `Shutdown`, `Start` all routed cleanly to `CmdFallback`.
  - All emitted warning, reset stack to `0o000100000`, restored `FEP> `, and allowed subsequent authentic command `Show Status` to run cleanly.
- Executed `test_empirical_multiple_consecutive_fallbacks_and_recovery`:
  - Interleaved: `Boot` $\rightarrow$ `Reset` $\rightarrow$ `Scan` $\rightarrow$ `Show Status` $\rightarrow$ `Set` $\rightarrow$ `Help` $\rightarrow$ `Start` $\rightarrow$ `Show Status`. All recovered without stack leakage.
- Executed `test_empirical_fullword_call_into_unmapped_kernel_space`:
  - `CallCompiledEven` with `CdrCode::Jump` into unmapped kernel space executed trampoline, reset stack to `0o000100000`, output diagnostic warning, and recovered prompt.

### 1.4 Vulnerability Mining & Confirmed Defects
1. **Defect 1: ASCII Backspace (`0o010` / 8) Misclassified as Printable Character**:
   - In `crates/xl1200-emu/src/macivory.rs` lines 617–622:
     ```rust
     // Fast printable check: if char < 0o177, it's printable ASCII -> fall through to HandlePrintable:
     words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
     words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
     words.push(packed_word_single(halfword(op::LESSP, AddressingMode::Immediate, 0o177)));
     let not_printable_idx = words.len();
     words.push(Word::default()); // placeholder for BRANCH_FALSE to SpecialChars
     ```
   - Because `0o010 < 0o177` evaluates to true, ASCII backspace `\b` (`0o010` = 8) falls through into `HandlePrintable` instead of reaching `HandleRubout` (lines 685–700).
   - Appends byte 8 into `SCRATCH_LINE_BUF` and increments `SCRATCH_LINE_LEN` from 0 to 1 on an empty line!
   - Empirically confirmed by test `test_adversarial_ascii_backspace_0o010_misclassified_as_printable`.
2. **Defect 2: Unmapped Trampoline Odd-Offset Branch Hazard**:
   - In `crates/xl1200-emu/src/macivory.rs` lines 1336–1341:
     ```rust
     let unmapped_start = start_addr + (words.len() as u32);
     for i in (0..200).step_by(2) {
         bus.write_word_ram(unmapped_start + i, Word::new(CdrCode::Next, DataType::Fixnum, fallback_addr << 1));
         bus.write_word_ram(unmapped_start + i + 1, packed_word_single(halfword(op::JUMP, AddressingMode::SP, 0)));
     }
     ```
   - The trampoline populates 200 words using a 2-word pattern: Word $2k$ pushes `fallback_addr`, Word $2k+1$ is `JUMP SP[0]`.
   - If guest code branches to an odd offset $2k+1$, it executes `JUMP SP[0]` without executing the push, popping an arbitrary word from the caller's stack and jumping to that location (e.g. address 0).
   - Furthermore, the trampoline is capped at 200 words; any jump beyond `unmapped_start + 200` hits uninitialized RAM (`0` / `DataType::Null`) and halts the CPU.
   - Empirically confirmed by test `test_adversarial_unmapped_odd_offset_trampoline_hazard`.

### 1.5 Workspace Test Suite Breakage (`cargo test --workspace`)
Running `nix develop --command cargo test --workspace` exited with code 101 due to 5 failures in `crates/xl1200-emu/tests/m2_5_challenger_tests.rs`:
- `test_challenger_hardware_queue_overflow_128_chars`: FAILED (test asserted `massive_cmd.len() == 128` on a 126-character literal).
- `test_challenger_empty_command_newline_only`: FAILED (`step_until_display_settled` helper broke prematurely on cycle 0 before guest CPU evaluated newline).
- `test_challenger_rubout_on_empty_buffer_stress_underflow`: FAILED (caused by Defect 1: `0o010` was treated as printable ASCII).
- `test_challenger_rubout_complete_erase_and_new_command`: FAILED (terminal cell display not erased and helper timing issue).
- `test_challenger_stack_stability_across_mixed_commands`: FAILED (sampled SP mid-instruction inside the polling loop where SP was `0o20001`).

---

## 2. Logic Chain

1. **CLI Commands & Basic Happy Paths**:
   - Observations 1.1, 1.2, and 1.3 show that the primary functionality implemented by the worker functions well for standard commands (`Show Status`, `Help`, `Hello`), clean direct unmapped entries at even offsets, and nominal polling loop iterations.
2. **From Observation 1.4 to Defect 1**:
   - The fast printable check in `macivory.rs` lines 617–622 tests only `char < 0o177`.
   - In ASCII/ISO-8859-1, characters `< 0o40` (space) are control characters, including `0o010` (Backspace), `0o012` (LF), `0o015` (CR), `0o007` (Bell).
   - Because `0o010 < 0o177` is true, typing ASCII Backspace (`\b`) appends `0o010` to the line buffer instead of erasing the previous character.
   - This directly breaks line editing when host feeds ASCII `\b` (`0o010`).
3. **From Observation 1.4 to Defect 2**:
   - Guest code compiled for Symbolics Ivory can jump to any halfword or word address.
   - Using a 2-word push-then-jump trampoline assumes callers only jump to even word offsets ($2k$). Calling an odd word offset ($2k+1$) executes `JUMP SP[0]` with an undefined TOS, causing erratic jumps or halts.
4. **From Observation 1.5 to Verification Requirement**:
   - Requirement 4 explicitly demands: `Run nix develop --command cargo test --workspace`.
   - The repository convention mandates that the entire workspace test suite must pass with 0 failures before a milestone can be approved.
   - Currently, `cargo test --workspace` fails with 5 failed tests.
   - Under the review-only constraint, challengers must not modify implementation code to fix bugs; failures must be reported as findings.

---

## 3. Caveats

- Challenger 2's dedicated test suite (`crates/xl1200-emu/tests/m2_5_challenger2_tests.rs`, 7 tests) passes completely (including the two adversarial tests proving Defects 1 and 2).
- The 5 failures in `crates/xl1200-emu/tests/m2_5_challenger_tests.rs` are partially due to test harness flaws (such as literal string length mismatch 126 vs 128 and premature break in `step_until_display_settled`), but also partially due to genuine guest implementation defects (Defect 1: ASCII backspace 8 misclassified as printable).

---

## 4. Conclusion

**VERDICT: REJECT**

Milestone 2.5 cannot be approved in its current state because:
1. `cargo test --workspace` fails (exit code 101).
2. Defect 1 (`0o010` / Backspace misclassification in `macivory.rs`) corrupts command line buffers when host tools send ASCII backspace codes.
3. Defect 2 (2-word unmapped trampoline asymmetry) exposes guest execution to erratic jumps or halts if unmapped subroutines are entered at odd offsets or beyond 200 words.

### Required Remediation Actions for Implementer:
1. **Fix Printable Range Check in `crates/xl1200-emu/src/macivory.rs`**:
   - Modify the character classification check so that only characters $\ge 0o40$ and $< 0o177$ fall through to `HandlePrintable`.
   - Characters $< 0o40$ (such as `0o010` / Backspace, `0o012` / LF, `0o015` / CR) must route to `SpecialChars` / `HandleRubout` / `DispatchReturn`.
2. **Harden Unmapped Trampoline in `macivory.rs`**:
   - Replace the 2-word push+jump trampoline with single-word instructions (e.g. packed instruction containing an immediate branch or a fullword call with `CdrCode::Jump`), or ensure both even and odd words push and jump safely.
   - Expand trampoline range beyond 200 words across the unmapped kernel space.
3. **Synchronize & Fix Workspace Tests in `m2_5_challenger_tests.rs`**:
   - Fix `test_challenger_hardware_queue_overflow_128_chars` literal length (126 $\rightarrow$ 128 chars).
   - In `step_until_display_settled`, do not break on cycle 0 when `SCRATCH_LINE_LEN == 0`.
   - In `test_challenger_stack_stability_across_mixed_commands`, ensure SP is sampled at the polling loop head (`0o0777551152`) where it is guaranteed to be stable at `0o20000`, rather than mid-instruction.

---

## 5. Verification Method

To independently reproduce and verify these findings:

1. **Run Challenger 2 Empirical Test Suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m2_5_challenger2_tests -- --nocapture
   ```
   *Result*: 7 passed, 0 failed (demonstrating deep stepping stack invariance, fallback recovery, and proving Defects 1 and 2).

2. **Run Full Workspace Test Suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   *Result*: Fails with exit code 101 (5 failures in `m2_5_challenger_tests.rs`).

3. **Verify CLI Workflows**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Hello" -s 1000 --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "invalid_test_cmd" -s 1000 --no-gui
   ```
