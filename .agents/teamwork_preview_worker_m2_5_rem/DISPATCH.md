## 2026-09-05T16:29:57Z

You are a Worker agent specializing in technical remediation.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_5_rem/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Project root: `/home/pl/projects/ivory/`

Reviewer & Challenger Reports with Full Defect Evidence:
- Reviewer 2 Report: `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m2_5_2/handoff.md`
- Challenger 1 Report: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_5_1/handoff.md`
- Challenger 2 Report: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_5_2/handoff.md`
- Previous Worker Handoff: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2_5/handoff.md`

## Exclusive File Write Ownership
You own:
- `crates/xl1200-emu/src/macivory.rs`
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/tests/m2_5_challenger_tests.rs`
- `crates/xl1200-emu/tests/m2_5_challenger2_tests.rs`
- `crates/xl1200-emu/tests/e2e_fep_tests.rs`
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/main.rs`

DO NOT modify files outside your ownership scope.

## Objective
Remediate all defects identified by Reviewer 2 and Challengers 1 & 2 in Milestone 2.5:

1. **Fix `op::SUB` Operand Inversion in `crates/xl1200-emu/src/cpu.rs` (lines 664–669)**:
   In SP-pop mode, the subtrahend resides on TOS above the minuend.
   Change lines 664–669:
   ```rust
   op::SUB | op::DIFFERENCE_32_BIT => {
       let arg2 = self.read_operand(inst, bus);
       let arg1 = self.pop_stack(bus);
       let diff = arg1.data().wrapping_sub(arg2.data());
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, diff));
   }
   ```
   This ensures `arg2` (the subtrahend on TOS) is read first, and `arg1` (the minuend beneath it) is popped second, computing `arg1 - arg2`.

2. **Line Length Decrement in `crates/xl1200-emu/src/macivory.rs` (lines 741–748)**:
   In `HandleRubout`, also update the line decrement to use immediate subtraction directly:
   ```rust
   words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
   words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
   words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
   words.push(packed_word_single(halfword(op::SUB, AddressingMode::Immediate, 1)));
   words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));
   ```
   This saves 1 instruction word and ensures `line_len - 1` is evaluated cleanly without underflow.

3. **Fix Printable Range Check in `crates/xl1200-emu/src/macivory.rs` (lines 617–623)**:
   In `LoopEntry`, the fast printable check `LESSP Immediate 0o177` currently treats all characters $< 127$ as printable ASCII, misclassifying ASCII Backspace `\b` (`0o010` = 8) as printable text.
   Ensure that control characters $< 0o40$ (especially `0o010` = 8, `0o012` = 10, `0o015` = 13) route to `SpecialChars` / `HandleRubout` / `DispatchReturn`.
   Specifically: check if `char < 0o40` (or `char == 0o010`) and branch to `SpecialChars` so Backspace `0o010` triggers `HandleRubout` instead of being appended to the line buffer!

4. **Type-Ahead Rubout Handling in `EmitAndFinish` (`crates/xl1200-emu/src/macivory.rs:1217–1236`)**:
   During output streaming type-ahead draining, when an incoming key is drained from `keyboard_input_queue`:
   Check if the key is a rubout (`0o210`, `0o177`, or `0o010`). If so, decrement `SCRATCH_LINE_LEN` (if $> 0$) instead of appending the rubout byte into `SCRATCH_LINE_BUF`.

5. **Harden Unmapped Trampoline in `macivory.rs:1336–1342`**:
   The current 2-word trampoline pattern (`Word 2k: push fallback_addr`, `Word 2k+1: JUMP SP[0]`) causes any jump to an odd word offset to pop the caller's stack instead of the fallback address.
   Harden this so both even and odd words branch safely to `fallback_addr` (e.g., using `Branch` or ensuring single-word instruction trampolines).

6. **Fix Test Suites**:
   - In `crates/xl1200-emu/tests/m2_5_challenger_tests.rs`: ensure literal lengths (e.g. 128 chars vs 126 chars) and helper functions (`step_until_display_settled`) align cleanly.
   - Run `nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests` (all 14 tests must pass).
   - Run `nix develop --command cargo test -p xl1200-emu --test m2_5_challenger2_tests` (all 7 tests must pass).
   - Run `nix develop --command cargo test -p xl1200-emu --test e2e_fep_tests` (all 22 tests must pass).
   - Run `nix develop --command cargo test -p xl1200-emu --test m4_challenger2_rem2_tests` (all 5 tests must pass).
   - Run `nix develop --command cargo test --workspace` (100% pass across all 5 crates).
