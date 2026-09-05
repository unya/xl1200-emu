# Milestone 2: Embedded Life-Support Handshake & Memory Mapping Handoff Report

## 1. Observation
1. **Historical Discrepancy in Communication Area Slots**:
   In `crates/xl1200-emu/src/life_support/comm_area.rs`, `slot::RESET_REQUEST` was originally slot 32, `slot::GUEST_STATUS` was slot 58, and `slot::CHANNEL_TABLE` was slot 21. However:
   - Slot 39 (`fep` in `docs/reference/macivory/substrate/include/embed.h`: `embCommArea.fep` bitfield struct) and Slot 41 (`signalInterruptVector` in `embed.h`) were misattributed or missing. `CONSOLE_CHANNEL` was previously defined as 41, whereas in `embed.h`, offset 41 is `signalInterruptVector` and console I/O is handled through standard cold load or command channels.
   - `crates/xl1200-emu/src/macivory.rs` had duplicated definitions of `CommAreaOffset` and `GuestStatus` that deviated from `comm_area.rs`.
2. **FEPReset Handshake Flow**:
   In `docs/reference/macivory/substrate/kernel/reset.c` and Genera embedding substrate, the host signals reset via `ResetRequest::FEPReset` (-1, `0xFFFF_FFFF`) in slot 32. Upon servicing the reset:
   - Slot 32 (`RESET_REQUEST`) is reset to `NoReset` (0).
   - Slot 39 (`FEP_STATUS`) transitions to `Running` (0).
   - Slot 58 (`GUEST_STATUS`) transitions to `GuestStatus::Running` (5).
   - Active circular queues across ColdLoad, Disk, HostFile, SCSI, Console, Network, and Command channels must be reinitialized/flushed (`put_index = 0`, `take_index = 0`).
3. **Memory Mapping & RAM Bounds**:
   - `Device-PROM` contains 17,120 words mapped at `0o777400000` (`0x0FFC0000`) through `0o777441337`.
   - `IFEP-Kernel` contains 49,019 words mapped in RAM starting immediately after `Device-PROM` at `0o777441340` (`0x0FFC42E0`) up to `0o777601132`.
   - `RomImage::empty()` initializes with 65,536 words (`Address::BOOT_ROM_WORDS`). If `bus.rom_base` is left at `rom.word_count()`, it blocks writes to the first 65,536 words. For MacIvory personality, setting `bus.rom_base = DEVICE_PROM_WORDS` (17,120) and enabling `bus.allow_rom_writes = true` allows bus addresses `0o777441340`..=`0o777601232` to access RAM seamlessly without being intercepted by read-only ROM.
4. **Command Execution Output**:
   - `nix develop --command cargo test --workspace` passed 100%: 43 unit tests in `xl1200_emu`, 16 integration tests in `e2e_fep_tests`, 20 tests in `m1_adversarial_tests`, 5 tests in `tape_tests`, 2 tests in `ivory_disasm`.
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui` stepped cleanly through the boot prom, correctly executing instructions through cycle 116.
   - `nix develop --command cargo clippy --lib -p xl1200-emu` produced zero warnings on our owned files.

## 2. Logic Chain
1. **Canonical Slot Alignment**:
   Based on Observation 1, aligning `slot::*` in `crates/xl1200-emu/src/life_support/comm_area.rs` directly with `embed.h`:
   - `CHANNEL_TABLE = 21`
   - `BOOT_DISK_CHANNEL = 22`
   - `COLD_LOAD_CHANNEL = 23`
   - `COMMAND_CHANNEL = 24`
   - `RESET_REQUEST = 32`
   - `FEP_STATUS = 39`
   - `SIGNAL_INTERRUPT_VECTOR = 41` (with deprecated alias `CONSOLE_CHANNEL = 41`)
   - `GUEST_STATUS = 58`
   Eliminating duplicated enum definitions in `crates/xl1200-emu/src/macivory.rs` and importing `GuestStatus` / `ResetRequest` / `slot::*` from `comm_area` guarantees single-source-of-truth consistency.
2. **Handshake Verification**:
   Based on Observation 2, `LifeSupportManager::poll` and `MacIvoryLifeSupport::poll_reset_request` check slot 32 for `ResetRequest::FEPReset` (`-1`). When triggered, they:
   - Clear slot 32 to `NoReset` (0).
   - Set slot 39 (`FEP_STATUS`) to `Running` (0).
   - Set slot 58 (`GUEST_STATUS`) to `Running` (5).
   - Invoke `reset_channels()` to reset `put_index` and `take_index` on all circular queues (ColdLoad display/kbd, Disk, HostFile, SCSI, Console, Network, Command).
3. **RAM Mapping Invariant**:
   Based on Observation 3, when booting MacIvory or loading `IFEP-Kernel`, setting `bus.rom_base = DEVICE_PROM_WORDS` (17,120) and `bus.allow_rom_writes = true` ensures that any address from `0o777441340` to `0o777601232` passes directly to RAM. Writing test words to `0o777441340`, `0o777601132`, and `0o777601232` and reading them back verifies that memory reads and writes succeed across the entire boundary.
4. **Host Big-Endian Byte Order**:
   All life support packet headers and words written to the communication area and cold load display buffers are 32-bit big-endian words where opcode bytes reside in bits `<31:24>`, matching the 68k MacIvory shared memory expectations (`embed.h`).

## 3. Caveats
- No caveats: all changes are strictly bounded within the three assigned files (`crates/xl1200-emu/src/life_support/comm_area.rs`, `crates/xl1200-emu/src/life_support/mod.rs`, `crates/xl1200-emu/src/macivory.rs`).
- The rest of the workspace and existing M1 test suites remained completely unbroken.

## 4. Conclusion
Milestone 2 (Embedded Life-Support Handshake & Memory Mapping) is completely implemented, verified, and passing:
- `embCommunicationArea` slots are aligned with `embed.h`.
- The `FEPReset` handshake and queue flush mechanism are active and verified by unit tests.
- `Device-PROM` (17,120 words) and `IFEP-Kernel` (49,019 words) memory mappings are configured with seamless RAM access extending from `0o777441340` through `0o777601232`.
- Big-endian 32-bit encoding is preserved across life-support channels and status registers.

## 5. Verification Method
To independently verify:
1. **Workspace Test Suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   Expected result: All 43 `xl1200-emu` unit tests, 16 `e2e_fep_tests`, 20 `m1_adversarial_tests`, and other workspace tests pass.
2. **MacIvory Stepping**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
   ```
   Expected result: Steps cleanly through boot prom past reset vector without crash.
3. **Clippy Quality Check**:
   ```bash
   nix develop --command cargo clippy --lib -p xl1200-emu
   ```
   Expected result: Zero warnings in `comm_area.rs`, `life_support/mod.rs`, or `macivory.rs`.
4. **Code Inspection**:
   Inspect `crates/xl1200-emu/src/life_support/comm_area.rs`, `crates/xl1200-emu/src/life_support/mod.rs`, and `crates/xl1200-emu/src/macivory.rs` for:
   - `slot::*` constants matching `embed.h`.
   - `FepCommStatus` and `FEPStatus` enums.
   - `reset_channels()` and `FEPReset` handling.
   - `DEVICE_PROM_WORDS`, `IFEP_KERNEL_WORDS`, and `bus.rom_base = DEVICE_PROM_WORDS`.
