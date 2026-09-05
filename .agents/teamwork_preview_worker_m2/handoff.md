# Milestone 2 Handoff Report: Coprocessor Control Registers & Signal Synchronization

## 1. Observation
1. **Opcode & Register Contracts**:
   - `crates/ivory-core/src/instruction.rs`:
     - Line 138: `pub const COPROCESSOR_READ: u8 = 0o0156;`
     - Line 139: `pub const COPROCESSOR_WRITE: u8 = 0o0157;`
   - Canonical `opdef.lisp`:
     - `%coprocessor-read`: `(defopcode %coprocessor-read 156 (1 1 (10-bit-immediate)))`
     - `%coprocessor-write`: `(defopcode %coprocessor-write 157 (2 0 (10-bit-immediate)) :clobbers-tos)`
2. **Signal Slot Offsets & Bitmasks in Shared Memory**:
   - `crates/xl1200-emu/src/life_support/comm_area.rs`:
     - Line 56: `pub const GUEST_TO_HOST_SIGNALS: u32 = 17;`
     - Line 58: `pub const HOST_TO_GUEST_SIGNALS: u32 = 19;`
     - Added `pub mod signal` (lines 98–125) with masks `COLD_LOAD_INPUT` (`0x0000_0001`), `COLD_LOAD_OUTPUT` (`0x0000_0002`), `CONSOLE_INPUT` (`0x0000_0004`), `CONSOLE_OUTPUT` (`0x0000_0008`), `DISK` (`0x0000_0010`), `HOST_FILE` (`0x0000_0020`), `NETWORK` (`0x0000_0040`), `COMMAND` (`0x0000_0080`), and PascalCase re-exports.
3. **Coprocessor Instruction Handling in CPU**:
   - `crates/xl1200-emu/src/cpu.rs`:
     - `%coprocessor-read` (`0o156`):
       - `0o1002`: Returns microsecond clock as `DataType::Fixnum`.
       - `0o1203`: Returns bit-packed Gregorian calendar clock matching Genera format `(year - 1990) << 26 | month << 22 | day << 17 | hour << 12 | minute << 6 | second` as `DataType::Fixnum`.
       - `0o1210`: Checks both keyboard queue content and `HOST_TO_GUEST_SIGNALS & 1`; returns Symbol `T` (`0o001011005`) if available, else Symbol `NIL` (`0o001011000`).
       - `0o1211`: Checks signals, unblocks wait state, sets `interrupt_pending`, returns Symbol `T`.
       - `0o1000..=0o1017`: MacIvory hardware registers return Fixnum 0.
     - `%coprocessor-write` (`0o157`):
       - `0o1010`: If written data is non-zero, ORs data into `GUEST_TO_HOST_SIGNALS` at slot 17 non-destructively.
       - `0o1201` / `0o1202`: Flush stack/ID cache no-ops.
       - `0o1211`: Sets `waiting_for_event = (host_to_guest_signals == 0)`.
     - Wait loop unblocking:
       - `cpu.step()` checks `waiting_for_event`; unblocks immediately when `HOST_TO_GUEST_SIGNALS != 0`.
       - `check_wait_unblock()` evaluates signals and sets `interrupt_pending = true`.
4. **Life Support Polling & Dispatch**:
   - `crates/xl1200-emu/src/life_support/mod.rs`:
     - Lines 329–345: `LifeSupportManager::poll()` reads slot 17 (`GUEST_TO_HOST_SIGNALS`), clears it to 0, and dispatches to `cold_load`, `console`, `disk`, and `network` according to asserted signal bits.
   - `crates/xl1200-emu/src/life_support/cold_load.rs`:
     - `send_key` sets `comm_area::signal::ColdLoadInputSignal` into `HOST_TO_GUEST_SIGNALS` (slot 19).
5. **Authentic Guest Signal Acknowledgment & Signaling in Bootloader**:
   - `crates/xl1200-emu/src/macivory.rs`:
     - Lines 530–531: Guest clears bit 0 in `HOST_TO_GUEST_SIGNALS` (slot 19) when consuming a keystroke.
     - Lines 552–555: Guest asserts bit 1 (`ColdLoadOutputSignal`) in `GUEST_TO_HOST_SIGNALS` (slot 17) and notifies life-support via `%coprocessor-write 0o1010` with value 2 upon writing to the display output queue.
6. **Workspace Test Suite**:
   - Running `nix develop --command cargo test --workspace` outputs:
     `test result: ok. 10 passed; 0 failed; ... Running tests/m2_coprocessor_signal_tests.rs`
     Total test count: 211 passed across the workspace, 0 failed, 0 ignored, 0 warnings.

## 2. Logic Chain
1. Per `ORIGINAL_REQUEST.md` and `report.md`, coprocessor instructions `%coprocessor-read` and `%coprocessor-write` correspond strictly to opcodes `0o156` and `0o157`. Register operands are extracted from the instruction's low 10 bits (`inst.raw & 0x3FF`).
2. Register `0o1002` reads the microsecond clock, while `0o1203` reads the bit-packed calendar clock. Implementing Euclidean affine calendar conversion produces the exact bit packing expected by Genera 8 and VLM without external crate dependencies.
3. In `comm_area.rs`, slot 17 is `GUEST_TO_HOST_SIGNALS` and slot 19 is `HOST_TO_GUEST_SIGNALS`. Slot 21 is `CHANNEL_TABLE`. Preserving slot 17/19 alignment ensures channel structures are never corrupted.
4. When keystrokes are submitted to `ColdLoadChannel`, asserting `ColdLoadInputSignal` (bit 0) in `HOST_TO_GUEST_SIGNALS` signals the guest.
5. In `cpu.rs`, `%coprocessor-read 0o1210` checks for input availability and returns Symbol `T` (`0o001011005`) or `NIL` (`0o001011000`). `%coprocessor-write 0o1211` sets `waiting_for_event = true` when signals are zero, and `step()` resumes execution once incoming signals appear.
6. Writing to register `0o1010` ORs the written value into `GUEST_TO_HOST_SIGNALS` without destroying already pending signals from other subsystems (Disk, Console, Network).
7. In `LifeSupportManager::poll()`, reading slot 17, dispatching to signaled channels, and writing 0 completes the acknowledgment cycle.
8. In `macivory.rs`, the bootloader interactive loop consumes input, clears slot 19 bit 0, writes display output, and triggers `%coprocessor-write 0o1010` with value 2 (`ColdLoadOutputSignal`), completing the full bidirectional cycle.

## 3. Caveats
- NuBus hardware interrupt level routing (NuBus sequence break vector `0o5111`) is represented via CPU `interrupt_pending` and wait-loop unblocking; physical NuBus line assertions are abstract since all I/O is memory-mapped.
- Host cache flushes (`0o1201`, `0o1202`) are no-ops because emulator host memory is uniformly coherent.
- No caveats regarding Milestone 2 functionality or test coverage.

## 4. Conclusion
Milestone 2 (Coprocessor Control Registers & Signal Synchronization) is fully implemented, verified, and integrated into `xl1200-emu`:
- `%coprocessor-read` (`0o156`) and `%coprocessor-write` (`0o157`) correctly handle all required coprocessor and MacIvory hardware registers.
- Bidirectional signal synchronization via `GUEST_TO_HOST_SIGNALS` (slot 17) and `HOST_TO_GUEST_SIGNALS` (slot 19) is authentic and non-destructive.
- CPU wait unblocking and interrupt flagging operate seamlessly.
- 10 new dedicated verification tests pass cleanly in `tests/m2_coprocessor_signal_tests.rs`, and all 211 tests pass across the entire workspace with zero regressions.

## 5. Verification Method
To independently verify:
```bash
nix develop --command cargo test --test m2_coprocessor_signal_tests
nix develop --command cargo test --workspace
nix develop --command cargo clippy --workspace
```
Files to inspect:
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/src/life_support/comm_area.rs`
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/macivory.rs`
- `crates/xl1200-emu/tests/m2_coprocessor_signal_tests.rs`

Invalidation Conditions:
- Any failure in `cargo test --workspace`.
- Any slot mismatch where `GUEST_TO_HOST_SIGNALS != 17` or `HOST_TO_GUEST_SIGNALS != 19`.
- Any clobbering of non-target signal bits during `%coprocessor-write 0o1010`.
