## 2026-09-05T15:36:18Z

You are a Worker agent.
Your working directory is: `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m2/`
Authoritative requirements file: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (You MUST read this file first before starting work).
Milestone 2 Specification Report: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_coproc_signals/report.md` (Read this file for complete register tables, slot mappings, signal bit definitions, and patch sketches).
Project plan: `/home/pl/projects/ivory/PROJECT.md`
Project root: `/home/pl/projects/ivory/`

## Exclusive Write Ownership
- `crates/xl1200-emu/src/cpu.rs`
- `crates/xl1200-emu/src/life_support/comm_area.rs`
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/macivory.rs`
- `crates/xl1200-emu/tests/m2_coprocessor_signal_tests.rs` (create new test suite)

DO NOT modify files outside your ownership scope.

## Objective
Implement and verify Milestone 2: Coprocessor Control Registers & Signal Synchronization per `report.md`:

1. **Coprocessor Instruction Handlers** in `crates/xl1200-emu/src/cpu.rs`:
   - `%coprocessor-read` (`0o156`):
     - `0o1002` (MicrosecondClock): returns microsecond timestamp (`DataType::Fixnum`).
     - `0o1203` (CalendarClock): returns Gregorian timestamp `(year - 1990) << 26 | month << 22 | day << 17 | hour << 12 | minute << 6 | second`.
     - `0o1210` (ConsoleInputAvailable): checks if keyboard queue has data or `host_to_guest_signals & 1 != 0`; returns Symbol `T` (`0o001011005`) if available, else Symbol `NIL` (`0o001011000`).
     - `0o1211` (WaitForEvent): returns Symbol `T`.
     - `0o1000..=0o1017` (MacIvory hardware registers): return 0 or cached register value.
     Pushes 1 word to TOS.
   - `%coprocessor-write` (`0o157`):
     Pops 1 word from TOS (`val`).
     - `0o1010` (Host Interrupt / micrDiagnosticAddress): Notify life-support without clobbering signal bits. If `val.data() != 0`, OR `val.data()` into `GUEST_TO_HOST_SIGNALS` (slot 17) rather than forcing `cur | 1`.
     - `0o1201` (FlushStackCache), `0o1202` (FlushIDCaches), `0o1211` (WaitForEvent): handle cleanly.
     Clobbers TOS (0 values returned).
   - Wait Unblocking: Add mechanism/flag in `cpu.rs` so that if `host_to_guest_signals != 0`, CPU wait loops immediately unblock.

2. **Shared Memory Signal Bitmasks** in `crates/xl1200-emu/src/life_support/comm_area.rs`:
   - Verify slots:
     - `GUEST_TO_HOST_SIGNALS = 17`
     - `HOST_TO_GUEST_SIGNALS = 19`
   - Define signal bit constants:
     - `ColdLoadInputSignal = 0x0000_0001` (bit 0)
     - `ColdLoadOutputSignal = 0x0000_0002` (bit 1)
     - `ConsoleInputSignal = 0x0000_0004` (bit 2)
     - `ConsoleOutputSignal = 0x0000_0008` (bit 3)
     - `DiskSignal = 0x0000_0010` (bit 4)
     - `HostFileSignal = 0x0000_0020` (bit 5)
     - `NetworkSignal = 0x0000_0040` (bit 6)
     - `CommandSignal = 0x0000_0080` (bit 7)

3. **Life-Support Signal Polling & Channel Integration** in `crates/xl1200-emu/src/life_support/mod.rs` & `cold_load.rs`:
   - In `cold_load.rs`: When `send_key` writes to `keyboard_input_queue` and queue was empty, assert `ColdLoadInputSignal` (bit 0) in `HOST_TO_GUEST_SIGNALS` (slot 19).
   - In `LifeSupportManager::poll()`: Read `GUEST_TO_HOST_SIGNALS` (slot 17). If non-zero, clear `GUEST_TO_HOST_SIGNALS` and dispatch to channel handlers:
     - `ColdLoadOutputSignal` (bit 1): `self.cold_load.poll(bus)`
     - `ConsoleOutputSignal` (bit 3): `self.console.poll(bus)`
     - `DiskSignal` (bit 4): `self.disk.poll(bus)`
     - `NetworkSignal` (bit 6): `self.network.poll(bus)`

4. **Authentic Guest Signal Acknowledgment** in `crates/xl1200-emu/src/macivory.rs`:
   - In `generate_coprocessor_bootloader()`:
     When character is consumed from `keyboard_input_queue`, clear bit 0 in `HOST_TO_GUEST_SIGNALS` (`slot 19`).
     When writing drawing characters to `display_output_queue`, assert `ColdLoadOutputSignal` (bit 1) in `GUEST_TO_HOST_SIGNALS` (`slot 17`) and signal host via `%coprocessor-write 0o1010`.

5. **Unit & Integration Tests** in `crates/xl1200-emu/tests/m2_coprocessor_signal_tests.rs`:
   - Test `%coprocessor-read` registers (`MicrosecondClock`, `CalendarClock`, `ConsoleInputAvailable`, `WaitForEvent`).
   - Test `%coprocessor-write` `0o1010` signal propagation.
   - Test bidirectional signal handshake (host queuing asserts signal bit 0, guest draining clears bit 0, guest drawing asserts bit 1, host poll drains and clears).
   - Verify 100% of workspace tests pass with `nix develop --command cargo test --workspace`.
