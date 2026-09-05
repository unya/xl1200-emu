# Challenger Handoff Report: Milestone 2.5 Adversarial Stress Testing

- **Agent**: Milestone 2.5 Challenger (`critic`, `specialist`)
- **Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_challenger_m2_5_1/`
- **Recipient**: Parent Orchestrator (`21e1df90-4b98-4fb9-8a47-3eed6d1f3a73`)
- **Verdict**: **REJECT** (Critical Defects Found in Rubout / Line Editing & Subtraction)

---

## 1. Observation

### 1.1 Test Execution Commands and Results
1. **Baseline Regression Suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test e2e_fep_tests
   ```
   *Result*: 22 passed; 0 failed.
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m4_challenger2_rem2_tests
   ```
   *Result*: 5 passed; 0 failed.

2. **Challenger Adversarial Stress Suite**:
   Test file: `crates/xl1200-emu/tests/m2_5_challenger_tests.rs`
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests
   ```
   *Result*: **10 passed; 4 failed**.

### 1.2 Verbatim Failure 1: Multi-Character Rubout Computes Inverted Difference
Test: `test_challenger_rubout_multichar_erase_sub_operand_inversion_bug`
```text
thread 'test_challenger_rubout_multichar_erase_sub_operand_inversion_bug' panicked at crates/xl1200-emu/tests/m2_5_challenger_tests.rs:378:5:
assertion `left == right` failed: CRITICAL BUG: Rubout computed 1 - line_len instead of line_len - 1! line_len is 0xFFFFFFFE (4294967294) instead of 2!
  left: 4294967294
 right: 2
```
And consequence test `test_challenger_rubout_complete_erase_and_new_command`:
```text
thread 'test_challenger_rubout_complete_erase_and_new_command' panicked at crates/xl1200-emu/tests/m2_5_challenger_tests.rs:421:5:
Show Status must execute after complete erase of prior input
```
Terminal output produced during complete erase attempt:
```text
FEShow StatusogusCommand123
Error: Unknown command 'TotallyBogusCommand123                                                                               
```

**Code Inspection**:
- `crates/xl1200-emu/src/cpu.rs`, lines 664–669:
  ```rust
  op::SUB | op::DIFFERENCE_32_BIT => {
      let arg1 = self.pop_stack(bus);
      let arg2 = self.read_operand(inst, bus);
      let diff = arg1.data().wrapping_sub(arg2.data());
      self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, diff));
  }
  ```
  `self.pop_stack(bus)` pops the Top-of-Stack (TOS, the 2nd operand pushed). `self.read_operand(inst, bus)` pops the item below TOS (the 1st operand pushed). `diff` calculates `arg1 - arg2 = (TOS) - (second item)`.
- `crates/xl1200-emu/src/macivory.rs`, lines 742–747:
  ```rust
  words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
  words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
  words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0))); // line_len pushed 1st
  words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));                         // 1 pushed 2nd (TOS)
  words.push(packed_word_single(halfword(op::SUB, AddressingMode::SP, 0)));          // computes 1 - line_len!
  words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));
  ```
  When `line_len = 3`, `op::SUB` evaluates `1 - 3 = -2 = 0xFFFF_FFFE (4294967294)`.

### 1.3 Verbatim Failure 2: Fast Printable Check Misclassifies ASCII Backspace (`0o010`)
Test: `test_challenger_rubout_on_empty_buffer_ascii_bs_0o010_bug`
```text
thread 'test_challenger_rubout_on_empty_buffer_ascii_bs_0o010_bug' panicked at crates/xl1200-emu/tests/m2_5_challenger_tests.rs:350:5:
assertion `left == right` failed: CRITICAL BUG: ASCII Backspace (0o010) was misclassified as printable character by LESSP 0o177 and incremented SCRATCH_LINE_LEN to 1!
  left: 1
 right: 0
```

**Code Inspection**:
- `crates/xl1200-emu/src/macivory.rs`, lines 617–623:
  ```rust
  // Fast printable check: if char < 0o177, it's printable ASCII -> fall through to HandlePrintable:
  words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
  words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
  words.push(packed_word_single(halfword(op::LESSP, AddressingMode::Immediate, 0o177)));
  let not_printable_idx = words.len();
  words.push(Word::default()); // placeholder for BRANCH_FALSE to SpecialChars
  ```
  `0o010` (ASCII 8 = Backspace) is $< 0o177$ (127). The check evaluates to `true`, falls through to `HandlePrintable`, appends `0o010` to `SCRATCH_LINE_BUF`, and increments `SCRATCH_LINE_LEN` to 1.
  The check in `SpecialChars` at line 698 (`EQUAL_NUMBER Immediate 0o010`) is dead and unreachable for `0o010`.

### 1.4 Verbatim Failure 3: Rubout / Backspace Ignored and Appended During Output Streaming
Test: `test_challenger_rubout_during_output_streaming_bug`
```text
thread 'test_challenger_rubout_during_output_streaming_bug' panicked at crates/xl1200-emu/tests/m2_5_challenger_tests.rs:455:5:
BUG: Rubout during output streaming was not handled by EmitAndFinish; command was corrupted!
```

**Code Inspection**:
- `crates/xl1200-emu/src/macivory.rs`, lines 1217–1236:
  ```rust
  // Check if keystroke was Return (0o215):
  words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
  words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
  words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o215)));
  push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::DispatchReturn);

  // Otherwise store in line buffer:
  words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_BUF));
  words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
  ...
  words.push(packed_word_single(halfword(op::ADD, AddressingMode::Immediate, 1)));
  ```
  `EmitAndFinish` checks only for Return (`0o215`). Rubout keystrokes (`0o210`, `0o177`, `0o010`) typed while output is streaming are treated as ordinary characters and stored into `SCRATCH_LINE_BUF`, corrupting subsequent command execution.

---

## 2. Logic Chain

1. **Premise 1 (R3 & Spec Miner Section 6, Feature 2)**:
   The FEP interactive command reader must support rubout and line editing: deleting the prior character, updating cursor position, and safely preventing underflow on an empty buffer.
2. **Observation 1**:
   In `test_challenger_rubout_multichar_erase_sub_operand_inversion_bug`, typing 3 characters followed by 1 rubout sets `SCRATCH_LINE_LEN` to `4294967294` (`0xFFFF_FFFE`).
3. **Trace 1**:
   In `cpu.rs:665-667`, `op::SUB` pops `arg1` (TOS) then pops `arg2` (stack below TOS) and calculates `arg1 - arg2`. Because `macivory.rs` pushes `line_len` then `1`, `op::SUB` evaluates `1 - line_len`. For `line_len = 3`, this produces `1 - 3 = -2 = 4294967294`.
   The worker's unit test `test_fep_rubout_handling` only tested 1 rubout on 5 characters ("Helpp"), producing `1 - 5 = -4`, which passed only because `CmdHelp` had a `< 4` comparison (`-4 < 4` is true). Multiple rubouts or erasing words completely causes `line_len` to oscillate wildly and causes `CmdUnknown` to enter a 4-billion iteration loop reading garbage RAM past the buffer.
4. **Observation 2**:
   In `test_challenger_rubout_on_empty_buffer_ascii_bs_0o010_bug`, sending `0o010` on an empty line increments `SCRATCH_LINE_LEN` to 1 instead of beeping.
5. **Trace 2**:
   `macivory.rs:620` checks `LESSP Immediate 0o177`. Character code `0o010` is 8. Since $8 < 127$, it falls through directly to `HandlePrintable`. Standard terminal backspaces are therefore echoed and stored as raw control characters.
6. **Observation 3**:
   In `test_challenger_rubout_during_output_streaming_bug`, typing a rubout while the guest is streaming output appends the rubout byte into `SCRATCH_LINE_BUF`.
7. **Trace 3**:
   `EmitAndFinish` (lines 1217–1236) drains keystrokes from `keyboard_input_queue` but only checks for Return (`0o215`), appending all other characters (including rubouts) directly into the line buffer.
8. **Conclusion**:
   The line editing and rubout handling requirements of Milestone 2.5 are broken in multiple critical ways and fail empirical verification.

---

## 3. Caveats
- Baseline tests (`e2e_fep_tests.rs` and `m4_challenger2_rem2_tests.rs`) pass because they avoid multi-character rubouts and do not inject `0o010`.
- Multi-command bursts without delays (Requirements Item 1) and hardware queue overflow $>32$ characters (Requirements Item 2) pass cleanly.
- Unrecognized commands and graceful fallback execute without halting the CPU.

---

## 4. Conclusion
Milestone 2.5 is **REJECTED**.

### Required Remediations for Worker:
1. **Fix `op::SUB` in `cpu.rs` (or `macivory.rs`)**:
   - In `cpu.rs` lines 664–669:
     ```rust
     op::SUB | op::DIFFERENCE_32_BIT => {
         let arg2 = self.read_operand(inst, bus);
         let arg1 = self.pop_stack(bus);
         let diff = arg1.data().wrapping_sub(arg2.data());
         self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, diff));
     }
     ```
     Ensure `arg2` is read first (popping TOS = 1) and `arg1` is popped second (`line_len`), so `diff = arg1 - arg2 = line_len - 1`. (Alternatively, if `cpu.rs` convention is maintained, adjust `macivory.rs` operand push order).
2. **Fix Fast Printable Check in `macivory.rs`**:
   - Printable ASCII is $0o40 \le c < 0o177$ (32 to 126).
   - Before falling through to `HandlePrintable`, verify $c \ge 0o40$ (or check for control codes first, branching to `SpecialChars`).
3. **Handle Rubout in `EmitAndFinish`**:
   - In `macivory.rs` `EmitAndFinish`, check if the incoming keystroke is rubout (`0o210`, `0o177`, `0o010`). If so, decrement `SCRATCH_LINE_LEN` (if $> 0$) instead of appending it to `SCRATCH_LINE_BUF`.

---

## 5. Verification Method

To independently reproduce the failures:
```bash
nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests
```

**Passing Criteria after Remediation**:
All 14 tests in `m2_5_challenger_tests.rs` must pass:
- `test_challenger_rubout_on_empty_buffer_ascii_bs_0o010_bug`: must keep `SCRATCH_LINE_LEN == 0` and emit Bell.
- `test_challenger_rubout_multichar_erase_sub_operand_inversion_bug`: must compute `3 - 1 = 2`.
- `test_challenger_rubout_complete_erase_and_new_command`: must successfully clear buffer and execute `Show Status`.
- `test_challenger_rubout_during_output_streaming_bug`: must correctly erase typed character during output stream.
