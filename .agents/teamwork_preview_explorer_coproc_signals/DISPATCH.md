## 2026-09-05T14:40:05Z

Objective:
Investigate Milestone 2 (Coprocessor Control Registers & Signal Synchronization) across the emulator architecture, life support, shared memory, and guest CPU execution.

Specifically investigate:
1. Coprocessor Instruction Opcodes:
   - `%coprocessor-read` (0o170) and `%coprocessor-write` (0o171) in `cpu.rs`: How are operands decoded? How should they dispatch to `LifeSupportManager`?
   - What registers exist (status, interrupt control, reset acknowledgement)? Check `docs/reference/macivory/substrate/embed.h`, `macivory.rs`, `comm_area.rs`.
2. Signal Bitmask Handshake:
   - `guest_to_host_signals` (slot 0x14 / 20) and `host_to_guest_signals` (slot 0x15 / 21) in `embCommunicationArea` (`0o001011000`).
   - Signal bits:
     - `ColdLoadInputSignal` (bit 0, 0x01)
     - `ColdLoadOutputSignal` (bit 1, 0x02)
     - `ConsoleInputSignal` (bit 2, 0x04)
     - `ConsoleOutputSignal` (bit 3, 0x08)
     - `DiskSignal` (bit 4, 0x10)
     - `NetworkSignal` (bit 6, 0x40)
   - How `ColdLoadChannel.keyboard_queue` insertion asserts `ColdLoadInputSignal` in `host_to_guest_signals`.
   - How guest CPU acknowledges or clears signals or notifies host via `%coprocessor-write`.
   - How guest interrupt line triggering or unblocking from wait loops is implemented when `host_to_guest_signals` are asserted.
3. Current Codebase State & Gaps:
   - Inspect `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/life_support/`, `crates/xl1200-emu/src/macivory.rs`.
   - Identify exactly what needs to be added, changed, or extended to support full signal synchronization.
