# Handoff Report: Milestone 2 Coprocessor Control Registers & Signal Synchronization

## 1. Observation
1. **Opcode Numbering Ground Truth**:
   - `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~` lines 374–375 (`Base: 8` per line 1):
     ```lisp
     (defopcode %coprocessor-read 156 (1 1 (10-bit-immediate)))
     (defopcode %coprocessor-write 157 (2 0 (10-bit-immediate)) :clobbers-tos)
     ```
   - `crates/ivory-core/src/instruction.rs` lines 138–145:
     ```rust
     pub const COPROCESSOR_READ: u8 = 0o0156;
     pub const COPROCESSOR_WRITE: u8 = 0o0157;
     pub const LDB: u8 = 0o0170;
     pub const CHAR_LDB: u8 = 0o0171;
     ```
   - `linux-vlm/emulator/ivory.h` lines 299–300: `OpcodeCoprocessorRead = 0156`, `OpcodeCoprocessorWrite = 0157`.
2. **Coprocessor Register Mapping**:
   - `og2/combined-release/sys.sct/sys2/macro.lisp.~126~` lines 1746–1753:
     `WRITE-MACIVORY-REGISTER` expands to `(%COPROCESSOR-WRITE VALUE (+ #O1000 REGISTER))`.
   - `og2/combined-release/sys.sct/i-sys/interrupts.lisp.~187~` lines 710–721:
     MacIvory sends host interrupt via `(write-MacIvory-register 8 0)` which maps to `(+ #o1000 8) = 0o1010` (`%COPROCESSOR-REGISTER-HOST-INTERRUPT`).
   - `og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~` lines 646–665 defines registers `0o1002` (Microsecond Clock), `0o1010` (Host Interrupt), `0o1200`..`0o1216` (Stack switch, cache flush, calendar clock, console input available, wait for event, disk channels).
3. **Communication Area Slot Offsets**:
   - `docs/reference/macivory/substrate/embed.h` lines 122–129 and `crates/xl1200-emu/src/life_support/comm_area.rs` lines 56–60:
     - `GUEST_TO_HOST_SIGNALS` is word offset **17** (`0x11`).
     - `LIVE_GUEST_TO_HOST_SIGNALS` is word offset **18** (`0x12`).
     - `HOST_TO_GUEST_SIGNALS` is word offset **19** (`0x13`).
     - `LIVE_HOST_TO_GUEST_SIGNALS` is word offset **20** (`0x14`).
     - `CHANNEL_TABLE` is word offset **21** (`0x15`).
   - `tests/m2_adversarial_tests.rs` lines 365–370 asserts these exact values:
     `assert_eq!(slot::GUEST_TO_HOST_SIGNALS, 17); assert_eq!(slot::HOST_TO_GUEST_SIGNALS, 19);`.
4. **Current Implementation State**:
   - `crates/xl1200-emu/src/cpu.rs` lines 1046–1072:
     `COPROCESSOR_READ` only supports `0o1002`.
     `COPROCESSOR_WRITE` writes `cur | 1` to `GUEST_TO_HOST_SIGNALS` on `0o1010` (corrupting non-ColdLoad signal bits).
   - `crates/xl1200-emu/src/life_support/mod.rs` lines 289–338:
     `poll()` does not check or clear `GUEST_TO_HOST_SIGNALS`.
   - `crates/xl1200-emu/src/macivory.rs` lines 491–564:
     Interactive loop in `generate_coprocessor_bootloader` polls queue memory directly without clearing `HOST_TO_GUEST_SIGNALS` (bit 0) or asserting `GUEST_TO_HOST_SIGNALS` (bit 1) and executing `%coprocessor-write 0o1010`.

## 2. Logic Chain
1. *From Observation 1*: The prompt's reference to `%coprocessor-read (0o170)` and `%coprocessor-write (0o171)` was an accidental transposition with `LDB` (`0o170`) and `CHAR_LDB` (`0o171`). The CPU execution engine and core instruction definitions already correctly assign opcodes `0o156` and `0o157`.
2. *From Observation 2*: In the 18-bit halfword, the 10-bit operand `inst.raw & 0x3FF` represents the register number. For reads, it takes 0 stack operands and pushes the result. For writes, it pops TOS and performs register-specific actions. Host interrupts are triggered by writing to `0o1010` (`0o1000 + 8`).
3. *From Observation 3*: In `embed.h` and `comm_area.rs`, slot 17 is `GUEST_TO_HOST_SIGNALS` and slot 19 is `HOST_TO_GUEST_SIGNALS`. Slot 20 (`0x14`) is `LIVE_HOST_TO_GUEST_SIGNALS` and slot 21 (`0x15`) is `CHANNEL_TABLE`. Writing to slot 21 as a signal mask would overwrite the channel table pointer, corrupting the virtual device list.
4. *From Observation 4*: `cpu.rs` clobbers `GUEST_TO_HOST_SIGNALS` by OR-ing 1 on every host interrupt write, which damages any concurrent disk/network signals. `LifeSupportManager` ignores `GUEST_TO_HOST_SIGNALS` completely, and `generate_coprocessor_bootloader` does not clear or assert signal bits.

## 3. Caveats
- No changes to source code were performed during this exploration (read-only per instructions).
- Physical hardware MacIvory NuBus interrupt routing (`micrHPSequenceBreak` at NuBus address `0xF0000008`) is bypassed in user-space emulation via direct memory polling in `LifeSupportManager::poll` and CPU dispatch hooks.
- Microsecond timing resolution is bounded by host OS `SystemTime` resolution.

## 4. Conclusion
Milestone 2 requires targeted updates in three areas:
1. `crates/xl1200-emu/src/cpu.rs`:
   - Expand `COPROCESSOR_READ` (0o156) to handle `0o1002` (MicrosecondClock), `0o1203` (CalendarClock), `0o1210` (ConsoleInputAvailableP), and `0o1211` (WaitForEvent).
   - Fix `COPROCESSOR_WRITE` (0o157) on `0o1010` to avoid clobbering the signal word (`cur | 1`), and support cache flush no-ops (`0o1201`, `0o1202`, `0o1204`).
2. `crates/xl1200-emu/src/life_support/mod.rs`:
   - Add signal bitmask polling and clearing (`GUEST_TO_HOST_SIGNALS`, slot 17) in `LifeSupportManager::poll()`.
   - Dispatch asserted signal bits to `cold_load`, `console`, `disk`, and `network` channel processors.
3. `crates/xl1200-emu/src/macivory.rs`:
   - Enhance `generate_coprocessor_bootloader()` to clear bit 0 (`ColdLoadInputSignal`) in `HOST_TO_GUEST_SIGNALS` upon consuming keystrokes, and assert bit 1 (`ColdLoadOutputSignal`) in `GUEST_TO_HOST_SIGNALS` with `%coprocessor-write 0o1010` when emitting text.

## 5. Verification Method
1. **Workspace Test Suite**:
   ```bash
   nix develop --command cargo test
   ```
   All 101 tests currently pass.
2. **Signal & Register Inspection**:
   - Inspect `crates/xl1200-emu/src/life_support/comm_area.rs`:
     Verify `slot::GUEST_TO_HOST_SIGNALS == 17` and `slot::HOST_TO_GUEST_SIGNALS == 19`.
   - Inspect `crates/xl1200-emu/src/cpu.rs` lines 1046–1072 for coprocessor read/write logic.
   - Inspect comprehensive findings report:
     `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_coproc_signals/report.md`.
