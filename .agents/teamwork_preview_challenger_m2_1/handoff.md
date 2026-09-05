# Milestone 2 Empirical Challenger Report

## 1. Observation
- **Instruction Disambiguation & Contract Verification**:
  - `crates/ivory-core/src/instruction.rs`:
    - `%coprocessor-read`: opcode `0o0156` (10-bit immediate operand in bits `<9:0>`), pushes 1 word to stack.
    - `%coprocessor-write`: opcode `0o0157` (10-bit immediate operand in bits `<9:0>`), pops 1 word from stack.
- **Microsecond Clock (`0o1002`) Monotonicity**:
  - Tested across 10,000 rapid consecutive reads via `%coprocessor-read 0o1002`.
  - Returned word has `DataType::Fixnum` and `CdrCode::Next`.
  - Clock values advanced monotonically without non-monotonic regressions (`t_{i+1} >= t_i`).
- **Calendar Clock (`0o1203`) Bitfield Layout & Gregorian Arithmetic**:
  - Tested `%coprocessor-read 0o1203`.
  - Returns `DataType::Fixnum` packing `(year - 1990) << 26 | month << 22 | day << 17 | hour << 12 | minute << 6 | second`.
  - Bit range validation: `second in 0..59`, `minute in 0..59`, `hour in 0..23`, `day in 1..31`, `month in 1..12`, `year_offset in 30..60` (current era 2020+).
  - Gregorian affine algorithm tested against calendar oracle across leap year days (2000-02-29, 2024-02-29), non-leap boundaries, and current date (2026-09-05).
- **Console Input Availability Predicate (`0o1210`)**:
  - Returned Symbol `T` (`0o001011005`) when `ColdLoadInputSignal` (bit 0) is set in slot 19 (`HOST_TO_GUEST_SIGNALS`) OR when `keyboard_input_queue` has unconsumed characters (`put != take`).
  - Returned Symbol `NIL` (`0o001011000`) when queue is empty and bit 0 is cleared.
  - Strict signal isolation verified: Asserting non-ColdLoad signals (Console `0x04`, Disk `0x10`, Network `0x40`, Command `0x80`) while queue is empty correctly returns Symbol `NIL`.
  - Ring buffer wraparound (`put < take`) and queue drain verified.
- **Wait For Event (`0o1211`) & Wait-Loop Idling / Unblocking**:
  - `%coprocessor-read 0o1211`: Always pushes Symbol `T` (`0o001011005`). If incoming signals are pending, clears `waiting_for_event` and sets `interrupt_pending = true`.
  - `%coprocessor-write 0o1211`: When `HOST_TO_GUEST_SIGNALS == 0`, sets `waiting_for_event = true`.
  - CPU execution during wait: Stepping while `waiting_for_event == true` increments `cycle_count` without advancing `pc` or executing instructions.
  - As soon as `HOST_TO_GUEST_SIGNALS != 0`, CPU immediately unblocks (`waiting_for_event = false`, `interrupt_pending = true`) on the next step.
- **Host Interrupt Signal Propagation (`0o1010`) & Slot Integrity**:
  - `%coprocessor-write 0o1010` pops TOS and performs non-destructive bitwise OR into slot 17 (`GUEST_TO_HOST_SIGNALS`).
  - Writing 0 preserves already pending signals in slot 17.
  - Verified multi-subsystem signal accumulation (`ColdLoadOutputSignal | ConsoleOutputSignal | DiskSignal | NetworkSignal`).
  - Verified strict memory isolation: Adjacent slots 16, 18, 19, 20, and slot 21 (`CHANNEL_TABLE`) remain untouched.
  - `LifeSupportManager::poll()` acknowledges guest signals by reading slot 17, dispatching channel handlers, and clearing slot 17 to 0.
- **Bootloader Interactive Loop Signal Lifecycle**:
  - Evaluated `generate_coprocessor_bootloader()` in `crates/xl1200-emu/src/macivory.rs`.
  - Upon receiving keystroke via `send_key`, guest bootloader consumes character, clears bit 0 in slot 19 (`HOST_TO_GUEST_SIGNALS`), writes display response, and executes `%coprocessor-write 0o1010` with value 2 (`ColdLoadOutputSignal`), which life support acknowledges and clears.
- **Automated Verification**:
  - `cargo test --test m2_challenger_stress_harness`: 8 passed, 0 failed.
  - `cargo test --test m2_coprocessor_signal_tests`: 10 passed, 0 failed.
  - `cargo test --test m2_signal_concurrency_stress_tests`: 8 passed, 0 failed.
  - `cargo test --test m2_adversarial_tests`: 15 passed, 0 failed.
  - `cargo test --test m2_challenger2_tests`: 12 passed, 0 failed.
  - `cargo test --workspace`: 219 tests passed, 0 failed, 0 warnings.
  - CLI binary verification: `xl1200-emu -- --macivory -s 500 -t --no-gui` and `xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui` ran without panics or illegal instruction halts.

## 2. Logic Chain
1. Opcodes `0o156` (`COPROCESSOR_READ`) and `0o157` (`COPROCESSOR_WRITE`) comply with canonical Ivory architecture (`opdef.lisp`) and VLM (`externals.c`).
2. Register decoding extracts the low 10 bits (`inst.raw & 0x3FF`), correctly routing `0o1002`, `0o1203`, `0o1210`, `0o1211`, and `0o1010`.
3. Communication area slot mapping preserves `GUEST_TO_HOST_SIGNALS = 17` and `HOST_TO_GUEST_SIGNALS = 19`, preventing corruption of `CHANNEL_TABLE` at slot 21.
4. Bitfield packing in `0o1203` accurately mirrors OpenGenera calendar structures and Euclidean affine date calculations.
5. Signal isolation in `0o1210` correctly rejects unrelated subsystem signals, returning Symbol `T` solely when keyboard data is present or `ColdLoadInputSignal` is asserted.
6. The wait-for-event mechanism in `0o1211` provides authentic CPU idling and reactive wakeup upon signal arrival.
7. Signal accumulation via `%coprocessor-write 0o1010` and clearance via `LifeSupportManager::poll()` implements authentic bidirectional handshake semantics.
8. All empirical stress tests pass cleanly with zero regressions.

## 3. Caveats
- Host cache flush registers (`0o1201`, `0o1202`) are implemented as no-ops since emulator host memory is uniformly coherent in modern RAM.
- Microsecond clock (`0o1002`) wraps around modulo $2^{32}$ every ~71.5 minutes, matching 32-bit Ivory hardware word limits.
- No functional regressions or failure modes were detected across 219 workspace tests.

## 4. Conclusion
**VERDICT: APPROVE**

The Milestone 2 implementation satisfies all functional, architectural, and adversarial requirements. Coprocessor read and write instructions, register decodings, signal bitmask handshakes, CPU wait-loop unblocking, and life-support polling execute with genuine guest CPU fidelity and complete workspace stability.

## 5. Verification Method
To independently reproduce:
```bash
nix develop --command cargo test --test m2_challenger_stress_harness
nix develop --command cargo test --test m2_coprocessor_signal_tests
nix develop --command cargo test --test m2_signal_concurrency_stress_tests
nix develop --command cargo test --workspace
nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui
```

Invalidation Conditions:
- Any non-monotonic decrement in microsecond clock (`0o1002`) within normal non-wrapping intervals.
- Any bit overlap or field corruption in calendar clock (`0o1203`).
- Return of Symbol `T` from `0o1210` when keyboard queue is empty and bit 0 is cleared, even if other signal bits are asserted.
- Failure of CPU to unblock from `waiting_for_event` when host signals are posted.
- Clobbering of pending signals or slot 21 when executing `%coprocessor-write 0o1010`.
