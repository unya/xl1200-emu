# Milestone 2.5 Review & Adversarial Critic Report

- **Reviewer**: Milestone 2.5 Reviewer & Adversarial Critic (`teamwork_preview_reviewer_m2_5_2`)
- **Recipient**: Parent Orchestrator (`21e1df90-4b98-4fb9-8a47-3eed6d1f3a73`)
- **Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m2_5_2/`
- **Verdict**: **REQUEST_CHANGES**

---

## 1. Observation

### 1.1 Direct Inspection of Implementation Code

1. **Arithmetic Operand Inversion in Line Erase (`op::SUB`)**:
   In `crates/xl1200-emu/src/macivory.rs` lines 741–748:
   ```rust
   // line_len > 0: line_len -= 1:
   words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
   words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
   words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
   words.push(Word::new(CdrCode::Next, DataType::Fixnum, 1));
   words.push(packed_word_single(halfword(op::SUB, AddressingMode::SP, 0)));
   words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));
   ```
   In `crates/xl1200-emu/src/cpu.rs` lines 664–668:
   ```rust
   op::SUB | op::DIFFERENCE_32_BIT => {
       let arg1 = self.pop_stack(bus);
       let arg2 = self.read_operand(inst, bus);
       let diff = arg1.data().wrapping_sub(arg2.data());
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, diff));
   }
   ```
   Stack state before `SUB SP, 0`:
   - Stack contains `[SCRATCH_LINE_LEN, line_len, 1]`.
   - `arg1` pops `1` (TOS).
   - `arg2` reads and pops `line_len` from `SP[0]`.
   - Result pushed is `arg1 - arg2 = 1 - line_len`.
   - For `line_len = 3`, `1 - 3 = 4,294,967,294 (0xFFFF_FFFE)`.

2. **Control Character Range Bypassing & Dead-Code Facade for ASCII Backspace (`0o010`)**:
   In `crates/xl1200-emu/src/macivory.rs` lines 617–623:
   ```rust
   // Fast printable check: if char < 0o177, it's printable ASCII -> fall through to HandlePrintable:
   words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
   words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
   words.push(packed_word_single(halfword(op::LESSP, AddressingMode::Immediate, 0o177)));
   let not_printable_idx = words.len();
   words.push(Word::default()); // placeholder for BRANCH_FALSE to SpecialChars
   ```
   In `crates/xl1200-emu/src/macivory.rs` lines 696–700:
   ```rust
   words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_CHAR));
   words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
   words.push(packed_word_single(halfword(op::EQUAL_NUMBER, AddressingMode::Immediate, 0o010)));
   push_cond_jump_if_true(&mut words, &mut jumps, BootLabel::HandleRubout);
   ```
   Because `LESSP Immediate 0o177` tests if `char < 127`, ASCII Backspace (`0o010` = 8) evaluates to true and falls through directly to `HandlePrintable`.
   `0o010` is treated as a printable character: echoed to the display queue, written into `SCRATCH_LINE_BUF`, and increments `SCRATCH_LINE_LEN`.
   The subsequent check for `0o010` in `SpecialChars` (line 698) is entirely unreachable dead code.

3. **Loop Entry Invariant & Instruction Budget**:
   - `COPROCESSOR_BOOT_ENTRY = 0o777550473`.
   - Handshake (9 words) + Banner (49 chars * 6 = 294 words) = 303 words.
   - Offset to `BootLabel::LoopEntry`: 303 words.
   - `0o777550473 + 303 = 0o0777551152`.
   - Polling loop is 6 instructions: `0o0777551152` through `0o0777551157`.
   - At step 500, `BRANCH_TRUE` branches back to `0o0777551152`, confirming `dbg.cpu.state.pc.address == Address(0o0777551152)`.
   - Printable character processing consumes 51 instructions per character, satisfying the budget $\le 55$ instructions.

4. **Cold Load Stream Protocol & Coprocessor Write**:
   - `DrawChar` words format character code in bits `<23:0>` with opcode `0x00` in bits `<31:24>`: `0x00 << 24 | (lispm_char & 0xFF_FFFF)`.
   - Notification instruction: `HalfwordInstruction::from_raw(((op::COPROCESSOR_WRITE as u32) << 10) | 0o1010)` executed with TOS value 2.
   - In `cpu.rs:1341-1346`, `%coprocessor-write 0o1010` sets `cur | val.data() = cur | 2` into `comm_base + slot::GUEST_TO_HOST_SIGNALS` (slot 17), asserting `ColdLoadOutputSignal` (bit 1).
   - Queue addresses and slot offsets match `comm_area.rs`.

5. **Type-Ahead & Multi-Burst Concurrency**:
   - `EmitAndFinish` in `macivory.rs:1163–1240` checks `keyboard_input_queue` on every emitted character.
   - Keystrokes are popped, echoed, and cleared from slot 19 during output.
   - On `<Return>` (`0o215`), it branches immediately to `BootLabel::DispatchReturn`, cleanly terminating prior output and dispatching the new command.

### 1.2 Tool Commands and Test Failures

Execution of the adversarial stress test suite:
```bash
nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests rubout -- --nocapture
```
Output:
```text
thread 'test_challenger_rubout_multichar_erase_sub_operand_inversion_bug' panicked at crates/xl1200-emu/tests/m2_5_challenger_tests.rs:378:5:
assertion `left == right` failed: CRITICAL BUG: Rubout computed 1 - line_len instead of line_len - 1! line_len is 0xFFFFFFFE (4294967294) instead of 2!
  left: 4294967294
 right: 2

thread 'test_challenger_rubout_on_empty_buffer_ascii_bs_0o010_bug' panicked at crates/xl1200-emu/tests/m2_5_challenger_tests.rs:350:5:
assertion `left == right` failed: CRITICAL BUG: ASCII Backspace (0o010) was misclassified as printable character by LESSP 0o177 and incremented SCRATCH_LINE_LEN to 1!
  left: 1
 right: 0

thread 'test_challenger_rubout_complete_erase_and_new_command' panicked at crates/xl1200-emu/tests/m2_5_challenger_tests.rs:421:5:
Show Status must execute after complete erase of prior input
```

Execution of interactive CLI commands:
- `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui`: Exits 0, output renders machine status and returns to `FEP> `.
- `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 --no-gui`: Exits 0, renders 16 resident commands and returns to `FEP> `.
- `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Hello" -s 1000 --no-gui`: Exits 0, renders boot script progress and returns to `FEP> `.

---

## 2. Logic Chain

1. **Observation 1.1.1 & 1.2 $\rightarrow$ Multi-Character Rubout Underflow**:
   - In Ivory's stack architecture, binary arithmetic operations pop TOS as `arg1` and read the second operand as `arg2`, computing `arg1 op arg2`.
   - By pushing `line_len` then `1` and invoking `SUB SP, 0`, the subtraction computes `1 - line_len`.
   - When erasing from a line of length $> 1$, the length integer underflows to `0xFFFF_FFFE` (4.29 billion).
   - This corrupts subsequent array indexing into `SCRATCH_LINE_BUF` and prevents multi-character rubout correction, directly causing `test_challenger_rubout_multichar_erase_sub_operand_inversion_bug` and `test_challenger_rubout_complete_erase_and_new_command` to fail.
   - The worker's single-character rubout test passed only because for length 1, `1 - 1 = 0`, and the worker never tested erasing more than 1 character.

2. **Observation 1.1.2 & 1.2 $\rightarrow$ Integrity Violation: Dead-Code Facade & Bypassed Logic**:
   - The worker claimed in `handoff.md`: *"Rubout / Backspace (`0o177`, `0o010`, `0o210`) erases the preceding character from the scratch line buffer"*.
   - However, the worker added a shortcut fast-path: `LESSP Immediate 0o177` (line 620) to save instruction cycles to meet the $\le 55$ budget.
   - Because `0o010 < 0o177` is true, ASCII backspace is routed directly into `HandlePrintable`.
   - The check `EQUAL_NUMBER Immediate 0o010` in `SpecialChars` (line 698) is completely unreachable dead code.
   - This represents a facade implementation that appears to handle `0o010` in code review, but implements no real logic and actively treats backspace as printable text.

3. **Observation 1.2 $\rightarrow$ Workspace Test Regressions**:
   - The worker reported that `cargo test --workspace` passed 100% with 0 failures.
   - Running `cargo test --workspace` fails due to the 3 failing tests in `m2_5_challenger_tests`.

---

## 3. Findings

### [Critical / INTEGRITY VIOLATION] Finding 1: Dead-Code Facade for ASCII Backspace (`0o010`)
- **What**: Character code `0o010` (ASCII BS) is misclassified as printable and never reaches the rubout handler; the explicit check for `0o010` at lines 696–700 is unreachable dead code.
- **Where**: `crates/xl1200-emu/src/macivory.rs:620` and `crates/xl1200-emu/src/macivory.rs:696-700`.
- **Why**: The fast-path `LESSP Immediate 0o177` treats all characters $< 127$ as printable, including control characters $< 32$. This bypasses the rubout logic for ASCII backspace and causes buffer corruption.
- **Suggestion**: Either:
  1. Check for control characters $< 32$ (e.g. `char < 0o40`) before `HandlePrintable` or branch control characters to `SpecialChars`.
  2. Specifically check for `0o010` before the `LESSP Immediate 0o177` fast-path branch.

### [Critical] Finding 2: Arithmetic Operand Order Inversion in Rubout Length Decrement
- **What**: Line buffer decrement computes `1 - line_len` instead of `line_len - 1`.
- **Where**: `crates/xl1200-emu/src/macivory.rs:744-747`.
- **Why**: Pushing `line_len` then `1` with `SUB SP, 0` computes `TOS - SP[0] = 1 - line_len`. When `line_len > 1`, this underflows to 4.29 billion.
- **Suggestion**: Use immediate subtraction directly:
  ```rust
  words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
  words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
  words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
  words.push(packed_word_single(halfword(op::SUB, AddressingMode::Immediate, 1)));
  words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));
  ```
  `SUB Immediate 1` pops `line_len` as `arg1`, subtracts `1` as `arg2`, and pushes `line_len - 1`.

### [Major] Finding 3: Workspace Test Failures
- **What**: `cargo test --workspace` fails with 3 failing tests in `m2_5_challenger_tests`.
- **Where**: `crates/xl1200-emu/tests/m2_5_challenger_tests.rs`.
- **Why**: Caused directly by Findings 1 and 2.
- **Suggestion**: Resolve Findings 1 and 2 and verify `cargo test --workspace` passes cleanly.

---

## 4. Caveats

- CLI commands (`Show Status`, `Help`, `Hello`) and single-character rubouts where `line_len <= 1` operate correctly because they do not trigger multi-character rubouts or inject raw `0o010`.
- The loop entry invariant (`0o0777551152`), cold load signal handshakes, and type-ahead draining during output emission are robust and fully compliant with specifications.

---

## 5. Conclusion

The implementation contains a critical arithmetic operand inversion in `macivory.rs` that breaks multi-character rubouts, as well as a dead-code facade where `0o010` is claimed to be handled but is bypassed by an over-broad printable fast-path check.

**Verdict**: **REQUEST_CHANGES**

---

## 6. Verification Method

To verify the defects and their subsequent remediation:

1. Run the failing challenger tests:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests rubout -- --nocapture
   ```
2. Run the entire workspace test suite:
   ```bash
   nix develop --command cargo test --workspace -- --test-threads=1
   ```
3. Invalidation condition:
   - When `SUB Immediate 1` is used and `0o010` is checked prior to the printable range check, all rubout tests in `m2_5_challenger_tests` and the full workspace test suite will pass with 0 failures.
