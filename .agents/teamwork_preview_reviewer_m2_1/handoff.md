# Milestone 2 Review & Adversarial Challenge Report

**Reviewer**: Reviewer 1 (Milestone 2)  
**Target Files**:
- `crates/xl1200-emu/src/life_support/comm_area.rs`
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/src/macivory.rs`  
**Reference Contracts**:
- `docs/reference/macivory/substrate/embed.h`
- `docs/reference/macivory/substrate/reset.c`
- `linux-vlm/life-support/embed.h`
- `PROJECT.md`  
**Verdict**: **APPROVE**

---

## 1. Observation

1. **Integrity & Authenticity Check**:
   - Inspected `crates/xl1200-emu/src/life_support/comm_area.rs`, `crates/xl1200-emu/src/life_support/mod.rs`, and `crates/xl1200-emu/src/macivory.rs`.
   - No hardcoded test responses or facade logic were present.
   - Genuine shared memory read/write logic exists for communication slots, device channel pointers, bitfield packing/unpacking, and RAM boundary mapping.
   - No shortcuts or external delegation bypassed the intended task.
   - Result: **INTEGRITY VERIFICATION PASSED**.

2. **Communication Area Slot Alignment**:
   In `crates/xl1200-emu/src/life_support/comm_area.rs` lines 35–95, slot constants match `docs/reference/macivory/substrate/embed.h` line-for-line:
   - Slot 21: `pub const CHANNEL_TABLE: u32 = 21;` (`embed.h:129`)
   - Slot 22: `pub const BOOT_DISK_CHANNEL: u32 = 22;` (`embed.h:130`)
   - Slot 23: `pub const COLD_LOAD_CHANNEL: u32 = 23;` (`embed.h:131`)
   - Slot 24: `pub const COMMAND_CHANNEL: u32 = 24;` (`embed.h:132`)
   - Slot 32: `pub const RESET_REQUEST: u32 = 32;` (`embed.h:145`)
   - Slot 39: `pub const FEP_STATUS: u32 = 39;` (`embed.h:152-160`)
   - Slot 41: `pub const SIGNAL_INTERRUPT_VECTOR: u32 = 41;` (`embed.h:162`)
   - Slot 58: `pub const GUEST_STATUS: u32 = 58;` (`embed.h:198`)
   - Bitfield `FepCommStatus` in `comm_area.rs:199-247` correctly encodes `status` in bits `<7:0>`, `cursor` at bit 8, `busy` at bit 9, `error` at bit 10, and `lisp_is_loaded` at bit 11, matching `embed.h:152-160` and `linux-vlm/life-support/embed.h:125-139`.
   - `crates/xl1200-emu/src/macivory.rs` lines 44-46 and 94-113 re-export and alias these canonical definitions rather than maintaining diverging duplicates.

3. **FEP Reset Handshake & Queue Reinitialization**:
   - In `crates/xl1200-emu/src/life_support/mod.rs` lines 285–310 and 221–276:
     ```rust
     ResetRequest::FEPReset => {
         bus.write_word(comm_base + slot::RESET_REQUEST, Word::new(CdrCode::Next, DataType::Fixnum, 0));
         bus.write_word(comm_base + slot::FEP_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()));
         bus.write_word(comm_base + slot::GUEST_STATUS, Word::new(CdrCode::Next, DataType::Fixnum, GuestStatus::Running as u32));
         self.reset_channels(bus);
     }
     ```
   - `reset_channels()` zeroes `put_index` and `take_index` on ColdLoad (display/kbd), Disk (command/status), HostFile (command/reply), SCSI (command/reply), Console (request/reply), Network (xmit/recv), and Command queues, and clears `pending_keys`.
   - In `crates/xl1200-emu/src/macivory.rs` lines 330–350:
     `poll_reset_request` clears `RESET_REQUEST`, sets `FEP_STATUS` to `Running`, sets `GUEST_STATUS` to `Running`, and zeroes `put_index` and `take_index` on cold-load display and keyboard queues.

4. **Memory Mapping & RAM Bounds**:
   - `crates/xl1200-emu/src/life_support/mod.rs` defines:
     `DEVICE_PROM_WORDS = 17120` (`0o41340`),
     `IFEP_KERNEL_WORDS = 49019`,
     `KERNEL_RAM_START = 0o777441340`,
     `KERNEL_RAM_END = 0o777601132`.
   - `crates/xl1200-emu/src/macivory.rs` defines matching constants:
     `DEVICE_PROM_WORDS = 17120`,
     `IFEP_KERNEL_WORDS = 49019`,
     `KERNEL_RAM_BASE = 0o777441340`,
     `KERNEL_RAM_END = 0o777601132`.
   - In both initializers, `bus.allow_rom_writes = true` is asserted. Writes to `KERNEL_RAM_START` through `KERNEL_RAM_END` and extended RAM (`0o777601232`) populate `bus.ram`, which takes precedence over ROM during read lookups.

5. **Independent Build and Test Executions**:
   - `nix develop --command cargo test --workspace` ran cleanly:
     - `ivory_disasm`: 2 passed
     - `ivory_tape`: 5 passed
     - `xl1200_emu` unit tests: 43 passed (including `test_embed_h_slot_alignment`, `test_fep_reset_handshake_and_queue_flush_mod`, `test_device_prom_and_ifep_kernel_memory_mapping_seamless`, `test_macivory_slot_alignment`, `test_macivory_fep_reset_handshake_and_queue_flush`, `test_macivory_kernel_mapping_and_seamless_ram_access`)
     - `e2e_fep_tests`: 16 passed
     - `m1_adversarial_tests`: 20 passed
     - Total: 86 passed, 0 failed.
   - `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`:
     Successfully stepped through reset vector past cycle 116 with clean batch execution (exit 0).
   - `nix develop --command cargo clippy --lib -p xl1200-emu`:
     Zero warnings across `comm_area.rs`, `life_support/mod.rs`, and `macivory.rs`.

---

## 2. Logic Chain

1. **Alignment with Master Specifications (Observation 2)**:
   The `embCommunicationArea` definitions in `comm_area.rs` directly correspond to `docs/reference/macivory/substrate/embed.h` (slots 21..24, 32, 39, 41, 58). Unifying `macivory.rs` to consume `comm_area::slot` removes the previous divergence where `CONSOLE_CHANNEL` was mistakenly defined at slot 41 instead of `signal_interrupt_vector`.

2. **Compliance with FEP Handshake Contract (Observation 3)**:
   Per `docs/reference/macivory/substrate/reset.c` lines 279–285 (`ResetCommArea(FALSE)`), receiving `FEPResetRequest` requires acknowledging the request (`reset_request = 0`), updating status indicators, and flushing guest/host queues to prevent stale command execution. Both `LifeSupportManager::poll` and `MacIvoryLifeSupport::poll_reset_request` follow this exact sequence and update `FEP_STATUS` (0 / `Running`) and `GUEST_STATUS` (5 / `Running`).

3. **Memory Window and Dual-Persona Routing (Observation 4)**:
   The `Device-PROM` (17,120 words) covers `0o777400000..=0o777441337`. The `IFEP-Kernel` (49,019 words) occupies `0o777441340..=0o777601132`. Because `0o777577777` marks the hardware boot ROM window boundary, words above that boundary fall in ordinary RAM, while words between `0o777441340` and `0o777577777` shadow the ROM. Setting `bus.allow_rom_writes = true` ensures that both segments are read/write accessible via `bus.ram`.

4. **Adversarial Analysis of Discrepancies**:
   - *Minor finding 1*: In `crates/xl1200-emu/src/macivory.rs` line 207, `ColdLoadOffset::CHANNEL_TYPE` is written as `5` with comment `// ChannelTypeColdLoad = 5`. However, in `embed.h` line 424 and `cold_load.rs` line 15, `EmbColdLoadChannelType` is `6` (type 5 is `EmbSCSIChannelType`). Because `main.rs` uses `LifeSupportManager::init` (which initializes `ColdLoadChannel` with type 6), this legacy discrepancy in `macivory.rs` does not affect the emulator runtime, but should be fixed for consistency.
   - *Minor finding 2*: In `crates/xl1200-emu/src/macivory.rs` line 54, the doc comment states `/// End address of IFEP-Kernel in RAM (0o777601232)`. The Rust constant definition on line 55 correctly evaluates to `KERNEL_RAM_BASE + IFEP_KERNEL_WORDS - 1` (`0o777601132`). The comment should be corrected to reflect `0o777601132`.

---

## 3. Caveats

- **Physical SCSI vs Coprocessor Emulation**: Standalone XL1200 motherboard hardware drivers (WD33C93 SCSI chip and Merlin framebuffer) remain unmapped; this is intentional as Coprocessor Life-Support Mode (`LifeSupportManager` / `embCommunicationArea`) is the designated emulation architecture.
- **Cold-Load Drawing & Keystroke Pipeline**: While channel queue clearing upon reset is verified, full terminal rendering and prompt synchronization (`--send-command`) belong to Milestone 3.

---

## 4. Conclusion

**Verdict**: **`APPROVE`**

Milestone 2 satisfies all architectural, correctness, and testing requirements:
- `embCommunicationArea` slot offsets match `embed.h` exactly.
- `ResetRequest::FEPReset` handshake, status transitions (`Running`), and queue flushes are functional and verified.
- Memory mapping for `Device-PROM` (17,120 words) and `IFEP-Kernel` (49,019 words) provides seamless read/write access across `0o777441340..=0o777601132`.
- All 86 workspace tests pass, and batch stepping runs cleanly with zero integrity violations.

### Recommended Minor Action Items for M3 / Polish:
1. In `crates/xl1200-emu/src/macivory.rs:207`, update channel type value from `5` to `6` (`EMB_COLD_LOAD_CHANNEL_TYPE`).
2. In `crates/xl1200-emu/src/macivory.rs:54`, update comment from `0o777601232` to `0o777601132`.

---

## 5. Verification Method

To independently reproduce verification:

1. **Workspace Test Suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   *Expected*: All 86 tests pass across `xl1200_emu`, `e2e_fep_tests`, `m1_adversarial_tests`, `ivory_disasm`, and `tape_tests`.

2. **MacIvory Personality Stepping**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
   ```
   *Expected*: Steps past reset vector (`0o777400100`), executes through cycle 116 without crashing, and exits cleanly.

3. **Static Analysis**:
   ```bash
   nix develop --command cargo clippy --lib -p xl1200-emu
   ```
   *Expected*: Zero warnings in `comm_area.rs`, `life_support/mod.rs`, or `macivory.rs`.

4. **Slot Inspection**:
   Inspect `crates/xl1200-emu/src/life_support/comm_area.rs` against `docs/reference/macivory/substrate/embed.h` to confirm slots 21..24, 32, 39, 41, and 58.
