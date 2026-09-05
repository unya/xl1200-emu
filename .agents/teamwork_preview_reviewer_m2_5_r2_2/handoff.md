# Reviewer & Critic Handoff Report: Milestone 2.5 Round 2 Verification

## Review Summary

**Verdict**: **REQUEST_CHANGES**

Milestone 2.5 Technical Remediation has successfully solved several low-level kernel issues (the `op::SUB` minuend/subtrahend operand inversion, the printable character fast-path budget in `HandlePrintable`, and the resetting of `SCRATCH_LINE_LEN` on entering `EmitAndFinish`). However, verification revealed **two blocking Critical issues**:

1. **CLI Execution Premature Termination & Truncation (Critical Finding 1)**:
   In `crates/xl1200-emu/src/main.rs:406`, the CLI checks `read_word(Address(0o000010002)).data() == 0` (`SCRATCH_LINE_LEN == 0`) to detect when a command response has completed emitting. Because Milestone 2.5 Remediation explicitly resets `SCRATCH_LINE_LEN` to 0 at the *start* of `EmitAndFinish` (`crates/xl1200-emu/src/macivory.rs:1174`), `SCRATCH_LINE_LEN` is already 0 while output emission is actively taking place. As a result, running the CLI with `--send-command` and `-s 1000` terminates prematurely when `display_queue.filled == 0`.
   - `Show Status`: Terminates at cycle 1018 with **zero** status output printed.
   - `Help`: Terminates at cycle 1000, truncated at 10 characters: `"Resident F"`.
   - `Hello`: Terminates at cycle 1000, truncated at 8 characters: `"Loading "`.
   - `unknown_cmd`: Terminates at cycle 2293, truncated at `"Error: Unknown command 'unknown_cmd"`.
   - In all four cases, the `FEP> ` prompt is never re-issued.

2. **Workspace Test Suite Regression / Failure (Critical Finding 2)**:
   `nix develop --command cargo test --workspace` fails (exit code 101) due to 4 test failures in `crates/xl1200-emu/tests/m2_5_round2_stress_tests.rs`:
   - `test_stress_rubout_empty_line_extended_iterations_and_bell`
   - `test_stress_ascii_backspace_0o010_erasure_and_command_completion`
   - `test_stress_typeahead_during_output_streaming_rubout_decrement`
   - `test_stress_rapid_multi_command_bursts_10_commands`

---

## 1. Observation

### 1.1 Instruction Budget & Fast Printable Path (Objective 1)
- **Command**: `nix develop --command cargo test -p xl1200-emu --test m4_challenger2_rem2_tests -- test_challenger2_long_keystroke_exceeding_hardware_queue_size_32`
- **Result**: Passed (1 passed; 0 failed).
- **Inspection in `crates/xl1200-emu/src/macivory.rs:620-660`**:
  - Line 620: `packed_word_single(halfword(op::LESSP_NO_POP, AddressingMode::Immediate, 0o40))` with `BRANCH_TRUE_AND_EXTRA_POP` to `SpecialChars`.
  - Line 625: `packed_word_single(halfword(op::LESSP, AddressingMode::Immediate, 0o177))` with `BRANCH_FALSE` to `SpecialChars`.
  - Line 653: `PUSH (SP, 255)` duplicates `line_len` on TOS, streamlining the line buffer store and increment sequence to 11 instructions.
  - Per-printable-character processing takes 47 cycles. All 71 keystrokes (70 printable characters + 1 `\r`) are drained in 3,945 instructions (< 4,000 budget limit).

### 1.2 Command Line Reset (Objective 2)
- **Inspection in `crates/xl1200-emu/src/macivory.rs`**:
  - Line 1173–1174:
    ```rust
    // 14. EmitAndFinish:
    labels.insert(BootLabel::EmitAndFinish, words.len());
    push_mem_write(&mut words, SCRATCH_LINE_LEN, 0);
    ```
  - Line 1371:
    ```rust
    push_mem_write(&mut words, SCRATCH_LINE_LEN, 0);
    push_jump_label(&mut words, &mut jumps, BootLabel::LoopEntry);
    ```
  - `SCRATCH_LINE_LEN` (`0o000010002`) is verified to be reset to 0 upon entering `EmitAndFinish` as well as upon returning to `LoopEntry`.

### 1.3 CLI Integration & Execution (Objective 3)
- **Command 1**: `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui`
  - **Output**:
    ```
    Symbolics Ivory Coprocessor FEP Release 3.3
    FEP>[*] Prompt FEP> detected: injecting command: "Show Status"
     Show Status[*] Injected command was fully consumed by FEP keyboard queue.


    [*] Batch stepping complete. Final cycle count: 1018
    ```
  - **Observation**: Zero status text was printed. Cycle count 1018. `FEP> ` prompt was not re-displayed.
- **Command 2**: `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 --no-gui`
  - **Output**:
    ```
    Symbolics Ivory Coprocessor FEP Release 3.3
    FEP>[*] Prompt FEP> detected: injecting command: "Help"
     Help[*] Injected command was fully consumed by FEP keyboard queue.

    Resident F
    [*] Batch stepping complete. Final cycle count: 1000
    ```
  - **Observation**: Truncated after 10 characters (`"Resident F"` out of 928 characters). Cycle count 1000. `FEP> ` prompt was not re-displayed.
- **Command 3**: `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Hello" -s 1000 --no-gui`
  - **Output**:
    ```
    Symbolics Ivory Coprocessor FEP Release 3.3
    FEP>[*] Prompt FEP> detected: injecting command: "Hello"
     Hello[*] Injected command was fully consumed by FEP keyboard queue.

    Loading 
    [*] Batch stepping complete. Final cycle count: 1000
    ```
  - **Observation**: Truncated after 8 characters (`"Loading "` out of 70+ characters). Cycle count 1000. `FEP> ` prompt was not re-displayed.
- **Command 4**: `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "unknown_cmd" -s 1000 --no-gui`
  - **Output**:
    ```
    Symbolics Ivory Coprocessor FEP Release 3.3
    FEP>[*] Prompt FEP> detected: injecting command: "unknown_cmd"
     unknown_cmd[*] Injected command was fully consumed by FEP keyboard queue.

    Error: Unknown command 'unknown_cmd
    [*] Batch stepping complete. Final cycle count: 2293
    ```
  - **Observation**: Truncated at `"Error: Unknown command 'unknown_cmd"` before closing quote and help suggestion. `FEP> ` prompt was not re-displayed.

### 1.4 Full Workspace Tests (Objective 4)
- **Command**: `nix develop --command cargo test --workspace`
- **Result**: Exited with code 101 (FAILED: 4 tests failed in `crates/xl1200-emu/tests/m2_5_round2_stress_tests.rs`).
- **Verbatim Failure 1**:
  ```
  thread 'test_stress_rubout_empty_line_extended_iterations_and_bell' panicked at crates/xl1200-emu/tests/m2_5_round2_stress_tests.rs:177:9:
  Iteration 1: bell must be active after rubout 0o177 on empty line
  ```
- **Verbatim Failure 2**:
  ```
  thread 'test_stress_ascii_backspace_0o010_erasure_and_command_completion' panicked at crates/xl1200-emu/tests/m2_5_round2_stress_tests.rs:214:5:
  assertion `left == right` failed: Line length must match typed bogus string
    left: 8
   right: 9
  ```
- **Verbatim Failure 3**:
  ```
  thread 'test_stress_typeahead_during_output_streaming_rubout_decrement' panicked at crates/xl1200-emu/tests/m2_5_round2_stress_tests.rs:303:5:
  Type-ahead with rubouts during output streaming produced unexpected command! Screen:
  Symbolics Ivory Coprocessor FEP Release 3.3
  FEP> Help
  abde
  Error: Unknown command 'abde'. Type 'help' for commands.
  FEP>
  ```
- **Verbatim Failure 4**:
  ```
  thread 'test_stress_rapid_multi_command_bursts_10_commands' panicked at crates/xl1200-emu/tests/m2_5_round2_stress_tests.rs:351:9:
  Terminal must contain echoed command 'Unknown1' from 10-command burst
  ```

---

## 2. Logic Chain

1. **Root Cause for CLI Early Exit (`main.rs:406`)**:
   - In `crates/xl1200-emu/src/main.rs:402-421`, after `command_consumed` becomes true and the initial `-s` step budget is exhausted, the CLI enters an evaluation completion loop:
     ```rust
     if command_consumed && !interrupted {
         for _ in 0..50000 {
             if let Some(ref ls) = dbg.life_support {
                 if ls.cold_load.display_queue.filled(&dbg.bus) == 0 && dbg.bus.read_word(Address(0o000010002)).data() == 0 {
                     break;
                 }
             }
             match dbg.step_instruction() { ... }
         }
     }
     ```
   - Prior to remediation, `SCRATCH_LINE_LEN` (`0o000010002`) retained the typed command length throughout execution and was only reset to 0 at line 1371 after string emission was complete.
   - Milestone 2.5 Remediation added `push_mem_write(&mut words, SCRATCH_LINE_LEN, 0);` at line 1174 (the very start of `EmitAndFinish`) to allow type-ahead buffering during emission.
   - Because `SCRATCH_LINE_LEN` is now 0 *during* output emission, whenever `display_queue.filled` is 0 (which occurs on the initial cycle before emission begins, or between display queue flush chunks), `main.rs:406` evaluates `true` and breaks out immediately.
   - In `crates/xl1200-emu/tests/e2e_fep_tests.rs:755-759`, this condition was correctly hardened by adding `&& dbg.cpu.state.pc.address == Address(0o0777551152)` (and `i > 20`), requiring the CPU to have returned to `LoopEntry`. However, `main.rs` was never updated to match.
   - Consequently, running the CLI with `-s 1000` causes all commands to abort prematurely without finishing emission or re-displaying the prompt, directly violating the Milestone 2.5 acceptance criteria.

2. **Root Cause for Workspace Test Failures (`m2_5_round2_stress_tests.rs`)**:
   - **Test 1 (`rubout_empty_line_extended_iterations_and_bell`)**: When iterating on rubouts on an empty line, key consumption clears the queue, but stepping through `SpecialChars` checks for return codes and rubouts before reaching `HandleRubout` and emitting `clsoBeep` takes ~60-70 cycles. The test allocates only 50 cycles after key consumption, causing `0o177` to fail when it was at instruction `PC=777551334` (`EQUAL_NUMBER Immediate 0o177`), only 3 instructions away from `HandleRubout`.
   - **Test 2 (`ascii_backspace_0o010_erasure_and_command_completion`)**: The test checks `keyboard_queue.filled == 0` for `"WrongName"`, which indicates the hardware queue is empty, but immediately asserts `SCRATCH_LINE_LEN == 9` before the guest CPU has executed the store and increment for the 9th character ('e').
   - **Test 3 (`typeahead_during_output_streaming_rubout_decrement`)**: The test calls `inject_keystroke` for `'a'`, `'b'`, `'c'`, `'\x08'`, `'d'` (which queues in `pending_keys`), but then calls `send_key(0o010)` directly on `keyboard_queue`. Because `send_key` bypasses `pending_keys`, `0o010` was placed at the front of `keyboard_queue` and executed on an empty buffer before `'a'` was ever processed.
   - **Test 4 (`rapid_multi_command_bursts_10_commands`)**: The test injects 10 commands simultaneously, but the stepping budget does not allow command 5 (`'Unknown1'`) to be reached.
   - In summary: `cargo test --workspace` does not pass 100%, failing Objective 4.

---

## 3. Caveats

- The core Ivory CPU instruction execution pipeline and macroinstruction implementations (`Ldb`, `Dpb`, `Aref1`, `Aset1`, `ReturnMultiple`, `SUB`) are verified fully functional with zero regressions in their respective unit test suites.
- When stepping with a high manual step count (e.g. `-s 20000`), `Show Status` does finish and output is correct, confirming that the guest bootloader logic is sound, but `main.rs` batch termination logic is defective.

---

## 4. Conclusion

The remediation work product cannot be approved in its current state:
1. **Critical Defect**: `crates/xl1200-emu/src/main.rs:406` prematurely aborts `--send-command` runs when `-s 1000` is used, leaving command outputs truncated or completely absent and failing the interactive CLI requirements.
2. **Critical Defect**: `cargo test --workspace` fails due to 4 test failures in `m2_5_round2_stress_tests.rs`.

**Final Verdict**: **REQUEST_CHANGES**

---

## 5. Verification Method

To independently verify these findings:

1. **Verify CLI Early Termination with `-s 1000`**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Hello" -s 1000 --no-gui
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "unknown_cmd" -s 1000 --no-gui
   ```
   *Observed*: Truncated outputs and cycle counts 1018, 1000, 1000, 2293; missing prompt `FEP> `.

2. **Verify Workspace Test Failures**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   *Observed*: 4 failed tests in `m2_5_round2_stress_tests.rs`.

3. **Verify Remediation of Instruction Budget**:
   ```bash
   nix develop --command cargo test -p xl1200-emu --test m4_challenger2_rem2_tests -- test_challenger2_long_keystroke_exceeding_hardware_queue_size_32
   ```
   *Observed*: Passed in 3,945 cycles (< 4,000 budget).
