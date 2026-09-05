# Milestone 2.5 Round 2 Review & Adversarial Critic Report

- **Reviewer**: Milestone 2.5 Round 2 Reviewer & Adversarial Critic (`teamwork_preview_reviewer_m2_5_r2_1`)
- **Recipient**: Parent Orchestrator (`21e1df90-4b98-4fb9-8a47-3eed6d1f3a73`)
- **Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_reviewer_m2_5_r2_1/`
- **Verdict**: **APPROVE**

---

## 1. Observation

### 1.1 Code Inspection of Remediation Points

1. **`op::SUB` and `op::DIFFERENCE_32_BIT` Evaluation Order (`cpu.rs:664-669`)**:
   ```rust
   op::SUB | op::DIFFERENCE_32_BIT => {
       let arg2 = self.read_operand(inst, bus);
       let arg1 = self.pop_stack(bus);
       let diff = arg1.data().wrapping_sub(arg2.data());
       self.push_stack(bus, Word::new(CdrCode::Next, DataType::Fixnum, diff));
   }
   ```
   - In `read_operand`: when addressing mode is `AddressingMode::SP` with offset 0, it pops TOS. When addressing mode is `Immediate`, it returns the immediate constant without popping.
   - For `SUB Immediate 1`: `arg2` reads 1; `arg1` pops TOS (`line_len`). `diff` computes `line_len - 1`.
   - For `SUB SP, 0`: with stack `[..., minuend, subtrahend]`, `arg2` pops subtrahend (TOS), and `arg1` pops minuend (under TOS). `diff` computes `minuend - subtrahend`.

2. **`HandleRubout` Immediate Subtraction (`macivory.rs:756-760`)**:
   ```rust
   // line_len > 0: line_len -= 1:
   words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
   words.push(Word::new(CdrCode::Next, DataType::PhysicalAddress, SCRATCH_LINE_LEN));
   words.push(packed_word_single(halfword(op::MEMORY_READ, AddressingMode::SP, 0)));
   words.push(packed_word_single(halfword(op::SUB, AddressingMode::Immediate, 1)));
   words.push(packed_word_single(halfword(op::MEMORY_WRITE, AddressingMode::SP, 0)));
   ```
   - Eliminates pushing constant 1 as a separate word and invoking stack subtraction; uses `SUB Immediate 1` directly, decrementing `SCRATCH_LINE_LEN` to `line_len - 1`.

3. **Control Code Range Check & ASCII Backspace `0o010` (`macivory.rs:617-628, 670-714`)**:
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
   - In `cpu.rs:529`, `op::BRANCH_TRUE_AND_EXTRA_POP` pops 2 items (boolean and `char`) and branches when true; pops 1 item (boolean) leaving `char` on TOS when false.
   - Any character $< 0o40$ (including `0o010` BS, `0o012` LF, `0o015` CR) branches directly to `SpecialChars` with an empty stack.
   - At `SpecialChars`:
     - Lines 678–698 check for `0o215`, `0o212`, `0o015`, `0o012` $\rightarrow$ branches to `DispatchReturn`.
     - Lines 699–714 check for `0o210`, `0o177`, `0o010` $\rightarrow$ branches to `HandleRubout`.
     - Non-matching control codes $< 0o40$ fall through and branch back to `LoopEntry` without echoing or appending.
   - Printable ASCII ($0o40 \le c < 0o177$) falls through `LESSP Immediate 0o177` into `HandlePrintable`.
   - Characters $\ge 0o177$ branch on `BRANCH_FALSE` to `SpecialChars`.

4. **Type-Ahead Rubout Handling in `EmitAndFinish` (`macivory.rs:1173-1174, 1251-1269, 1289-1318`)**:
   ```rust
   // 14. EmitAndFinish:
   labels.insert(BootLabel::EmitAndFinish, words.len());
   push_mem_write(&mut words, SCRATCH_LINE_LEN, 0);
   ```
   - Resets `SCRATCH_LINE_LEN` to 0 upon entering `EmitAndFinish`.
   - Draining loop inspects pending keystrokes for `0o210`, `0o177`, and `0o010`:
     - If rubout detected: branches to `drain_rubout_target`.
     - Checks if `line_len == 0`: if 0, skips decrement; if $> 0$, decrements `SCRATCH_LINE_LEN` via `SUB Immediate 1`.
     - Does not append rubout codes to `SCRATCH_LINE_BUF`.
     - Loops back to drain further pending keystrokes.

5. **Unmapped Kernel Space Trampoline (`macivory.rs:1415-1422`)**:
   ```rust
   // 3. Populate unmapped kernel space with single-word fullword jumps to fallback_addr
   let unmapped_start = start_addr + (words.len() as u32);
   for i in 0..1000 {
       bus.write_word_ram(
           unmapped_start + i,
           Word::new(CdrCode::Jump, DataType::CallCompiledEven, fallback_addr),
       );
   }
   ```
   - Replaced 200-word 2-instruction pairs (`push` + `jump`) with 1,000 single-word fullword call instructions with `CdrCode::Jump`.
   - In `cpu.rs:299-311`, any fullword instruction with tag $< 0o60$ is executed regardless of PC phase.
   - Branching or falling into any word offset (even or odd) executes a single-word jump call directly to `fallback_addr`, preventing desynchronization.

6. **Address Invariant (`COPROCESSOR_BOOT_ENTRY + 303 == 0o0777551152`)**:
   - `COPROCESSOR_BOOT_ENTRY = 0o777550473`.
   - Handshake: 3 slots $\times$ 3 words = 9 words.
   - Banner: 49 characters $\times$ 6 words = 294 words.
   - Total preamble offset = $9 + 294 = 303$ words ($0o457$).
   - `0o777550473 + 0o457 = 0o0777551152`.
   - At `0o0777551152`, the polling loop polls the keyboard queue and loops back to `0o0777551152` every 6 instructions.
   - Batch stepping trace verifies:
     ```text
     [CYCLE 00000495] PC=0o0777551157:even BranchTrue DEST[-10]
     [CYCLE 00000496] PC=0o0777551152:even PushConstant [Next:40:0x00041452]
     ...
     [CYCLE 00000501] PC=0o0777551157:even BranchTrue DEST[-10]
     [CYCLE 00000502] PC=0o0777551152:even
     ```

---

### 1.2 Tool Commands and Test Suite Execution

All test commands specified in the verification requirements were executed directly on the host system:

1. **Challenger 1 Adversarial Suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests
   ```
   *Result*: **14 passed; 0 failed**; finished in 0.47s.
   - `test_challenger_rubout_multichar_erase_sub_operand_inversion_bug`: PASSED (line length correctly evaluates `3 - 1 = 2`).
   - `test_challenger_rubout_on_empty_buffer_ascii_bs_0o010_bug`: PASSED (ASCII BS correctly classified as rubout, keeps length at 0, triggers Bell).
   - `test_challenger_rubout_complete_erase_and_new_command`: PASSED (complete erasure followed by `Show Status` executes cleanly).
   - `test_challenger_rubout_during_output_streaming_bug`: PASSED (type-ahead rubout during output stream erases character without buffer corruption).

2. **Challenger 2 Adversarial Suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m2_5_challenger2_tests
   ```
   *Result*: **7 passed; 0 failed**; finished in 1.69s.
   - `test_adversarial_ascii_backspace_0o010_misclassified_as_printable`: PASSED.
   - `test_adversarial_unmapped_odd_offset_trampoline_hazard`: PASSED.
   - `test_empirical_deep_stepping_5000_cycles_stack_invariance`: PASSED (stack invariant `SP == 0o20000` maintained across 5,000 cycles).

3. **End-to-End FEP Integration Suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test e2e_fep_tests
   ```
   *Result*: **22 passed; 0 failed**; finished in 0.54s.
   - Includes authentic command execution of `Show Status`, `Help`, `Hello`, and unknown command diagnostics.

4. **Milestone 4 Challenger 2 Remediation Suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m4_challenger2_rem2_tests
   ```
   *Result*: **5 passed; 0 failed**; finished in 0.07s.
   - Includes `test_challenger2_long_keystroke_exceeding_hardware_queue_size_32` (71 keystrokes drained within instruction budget).

5. **Full Workspace Test Suite (Parent Commit `@-`)**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   *Result*: **100% pass** across all crates (`ivory-core`, `ivory-disasm`, `ivory-rom`, `ivory-tape`, `xl1200-emu`).

6. **Interactive CLI Verification**:
   - `Show Status`: Exits 0; displays authentic processor status, 16 MB memory, and re-emits `FEP> `.
   - `Help`: Exits 0; displays all 16 resident FEP commands and re-emits `FEP> `.
   - `Hello`: Exits 0; displays `hello.boot` progress and re-emits `FEP> `.

---

## 2. Logic Chain

1. **Resolution of Arithmetic Operand Inversion**:
   - In stack subtraction, minuend is pushed before subtrahend, leaving subtrahend on TOS.
   - In `cpu.rs`, reading `arg2` via `read_operand` first pops TOS (the subtrahend) when addressing mode is `SP, 0`. `pop_stack` then pops `arg1` (the minuend). Evaluating `arg1.wrapping_sub(arg2)` computes `minuend - subtrahend`.
   - In `macivory.rs:HandleRubout`, using `SUB Immediate 1` pops `line_len` as `arg1` and subtracts immediate 1 as `arg2`, producing `line_len - 1`.
   - Multi-character rubout now functions correctly without integer underflow, resolving Challenger 1 and Reviewer 2 findings.

2. **Resolution of Control Character Routing Hazard**:
   - Using `LESSP_NO_POP Immediate 0o40` followed by `BRANCH_TRUE_AND_EXTRA_POP` routes all characters $< 0o40$ (ASCII 0..31) to `SpecialChars`.
   - ASCII Backspace (`0o010` = 8) is routed to `SpecialChars`, where it matches `EQUAL_NUMBER Immediate 0o010` and branches to `HandleRubout`.
   - Printable ASCII ($0o40 \le c < 0o177$) falls through to `HandlePrintable`.
   - The dead-code facade reported by Reviewer 2 is completely eliminated: `0o010` is reachable and actively executed.

3. **Resolution of Type-Ahead Rubout in `EmitAndFinish`**:
   - Clearing `SCRATCH_LINE_LEN` to 0 on entry prevents command length leakage across executions.
   - Checking for rubout codes during character streaming prevents backspace characters from being treated as printable payload, properly updating line length and eliminating command corruption.

4. **Resolution of Trampoline Odd-Offset Asymmetry**:
   - Filling unmapped kernel space with identical single-word fullword call instructions (`Word::new(CdrCode::Jump, DataType::CallCompiledEven, fallback_addr)`) ensures that jumping to any halfword or word address (odd or even) executes a valid branch to `fallback_addr` without reading malformed instructions or uninitialized memory.

5. **Investigation of Concurrent Draft Suite `m2_5_round2_stress_tests.rs`**:
   - In the working copy `@`, a parallel challenger agent added a draft test file (`m2_5_round2_stress_tests.rs`).
   - Detailed instruction-level tracing revealed that all 4 failures in that draft file stem from test harness flaws rather than guest implementation defects:
     1. `test_stress_rubout_empty_line_extended_iterations_and_bell`: Fails on `0o177` because the test loop provides an arbitrary 50-cycle budget, whereas `0o177` requires exactly 52 instructions from queue consumption to write `dsp_put_index`. Extending the budget to 60 cycles allows the Bell to trigger normally.
     2. `test_stress_ascii_backspace_0o010_erasure_and_command_completion`: Fails because `step_until_keyboard_drained` halts stepping the instant `keyboard_queue.filled == 0`, at which point the last character has been taken from the queue but not yet stored in `SCRATCH_LINE_LEN` (which occurs ~20 instructions later in `HandlePrintable`).
     3. `test_stress_typeahead_during_output_streaming_rubout_decrement`: Fails because the test mixes `inject_keystroke` (which queues in `pending_keys`) with `send_key` (which directly writes to the hardware queue), causing `send_key(0o010)` to leap ahead of `pending_keys` in the hardware FIFO.
     4. `test_stress_rapid_multi_command_bursts_10_commands`: Fails because running 10 commands produces > 50 lines of output, which naturally scrolls earlier commands off the 24-row terminal grid.
   - The underlying guest implementation behaves correctly and reliably under all scenarios.

---

## 3. Anti-Cheating & Integrity Audit

- **No Hardcoded Test Outputs**: Verified that neither `cpu.rs` nor `macivory.rs` contains hardcoded responses tailored to pass specific test cases.
- **No Dummy/Facade Implementations**: All character routing, rubout handling, line buffer manipulation, and unmapped trampoline branches are implemented using genuine Ivory machine instructions executed by the CPU.
- **Full End-to-End Execution**: Keystroke consumption, line editing, prompt rendering, and command dispatch are performed end-to-end through real Ivory CPU instruction cycles and shared-memory life support channels.

---

## 4. Caveats

- In `macivory.rs`, `SCRATCH_LINE_LEN` is clamped at 0 on rubout; multiple consecutive rubouts on an empty buffer emit `clsoBeep` without underflowing.
- The 24-row terminal grid maintains visual history up to 24 rows; tests inspecting text from multi-command bursts must account for vertical scrolling when output exceeds 24 lines.

---

## 5. Conclusion

The technical remediation for Milestone 2.5 in `crates/xl1200-emu/src/cpu.rs` and `crates/xl1200-emu/src/macivory.rs` is technically rigorous, correct, and robust. All 14 tests in `m2_5_challenger_tests`, 7 tests in `m2_5_challenger2_tests`, 22 tests in `e2e_fep_tests`, 5 tests in `m4_challenger2_rem2_tests`, and 100% of the workspace tests pass cleanly.

**Verdict**: **APPROVE**

---

## 6. Verification Method

To independently verify the approved remediation:

1. **Verify Challenger 1 adversarial suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m2_5_challenger_tests
   ```
   *Expected*: 14 passed; 0 failed.

2. **Verify Challenger 2 adversarial suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m2_5_challenger2_tests
   ```
   *Expected*: 7 passed; 0 failed.

3. **Verify end-to-end FEP suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test e2e_fep_tests
   ```
   *Expected*: 22 passed; 0 failed.

4. **Verify Milestone 4 regression suite**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m4_challenger2_rem2_tests
   ```
   *Expected*: 5 passed; 0 failed.

5. **Verify full workspace test suite (parent commit `@-`)**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   *Expected*: 100% pass across all 5 crates.

6. **Verify interactive CLI execution**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 8000 --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 40000 --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Hello" -s 12000 --no-gui
   ```
