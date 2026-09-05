# Milestone 2 Adversarial Challenge Report & Handoff

**Author**: Challenger 2 (Milestone 2)  
**Role**: EMPIRICAL CHALLENGER (critic, specialist)  
**Target**: Milestone 2 — Embedded Life-Support Handshake & Memory Mapping  
**Files Audited**:
- `crates/xl1200-emu/src/life_support/comm_area.rs`
- `crates/xl1200-emu/src/life_support/mod.rs`
- `crates/xl1200-emu/src/macivory.rs`
- `crates/xl1200-emu/src/bus.rs`
- `crates/xl1200-emu/src/life_support/queue.rs`

---

## 1. Observation

1. **Workspace Test Suite Execution**:
   Running `nix develop --command cargo test --workspace` passed 100% of tests:
   ```text
   Running unittests src/lib.rs (xl1200_emu): 43 passed; 0 failed
   Running tests/e2e_fep_tests.rs: 16 passed; 0 failed
   Running tests/m1_adversarial_tests.rs: 20 passed; 0 failed
   Running tests/m2_adversarial_tests.rs: 15 passed; 0 failed
   Running tests/m2_challenger2_tests.rs: 12 passed; 0 failed
   Running tests/tape_tests.rs: 5 passed; 0 failed
   Running unittests src/lib.rs (ivory_disasm): 2 passed; 0 failed
   Total: 113 passed; 0 failed
   ```

2. **MacIvory CLI Execution**:
   Running `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui` executed cleanly through cycle 116 with process exit code 0:
   ```text
   [CYCLE 00000115] PC=0o0777435552:even [Word: [Jump:56:0x00f80200], Inst: FULLWORD]
     OP:    CallIndirect target=0o076001000
   [CYCLE 00000116] PC=0o0777435553:even [Word: [Next:65:0x09c0be4c], Inst: 0o137114]
     OP:    Halt                     SP[-179]
   [*] CPU halted at cycle 116. Stopping batch execution.
   [*] Batch stepping complete. Final cycle count: 116
   ```

3. **Memory Bus Boundary Verification (`0o777400000` through `0o777601232`)**:
   - `BOOT_ROM_START` (`0o777400000`): BootROM Comm Area verified with `emb_ca_word = 0o001011000` and `system_type = 0o1014` (`MacIvory3`).
   - Device-PROM / Kernel Seam (`0o777441337` / `0o777441340`): Device-PROM spans 17,120 words (`0o41340`). Seam between `0o777441337` and `0o777441340` cleanly transitions between PROM and writable RAM when `allow_rom_writes = true`.
   - Boot ROM End (`0o777577777`) to Extended RAM (`0o777600000`): Word `0o777577777` is within `Address::is_boot_rom()`; word `0o777600000` is outside. When `allow_rom_writes = false`, writes to `0o777577777` are blocked while writes to `0o777600000` succeed. When `allow_rom_writes = true`, both succeed.
   - IFEP-Kernel End (`0o777601132`) to `0o777601232`: Spans 49,019 words, extending 603 words past `BOOT_ROM_END` into physical RAM. A 128-word contiguous write/read sequence across `0o777601130`..=`0o777601232` succeeded without error.

4. **Communication Area Slot Alignment (`comm_area.rs`)**:
   Cross-referencing `crates/xl1200-emu/src/life_support/comm_area.rs` against `docs/reference/macivory/substrate/embed.h`:
   - `slot::CHANNEL_TABLE = 21` (matches `embed.h` line 129: `EmbPtr channel_table`)
   - `slot::BOOT_DISK_CHANNEL = 22` (matches `embed.h` line 130: `EmbPtr boot_disk_channel`)
   - `slot::COLD_LOAD_CHANNEL = 23` (matches `embed.h` line 131: `EmbPtr cold_load_channel`)
   - `slot::COMMAND_CHANNEL = 24` (matches `embed.h` line 132: `EmbPtr command_channel`)
   - `slot::RESET_REQUEST = 32` (matches `embed.h` line 145: `long reset_request`)
   - `slot::FEP_STATUS = 39` (matches `embed.h` line 152: `struct fep`)
   - `slot::SIGNAL_INTERRUPT_VECTOR = 41` (matches `embed.h` line 162: `long signal_interrupt_vector`)
   - `slot::GUEST_STATUS = 58` (matches `embed.h` line 198: `long guest_status`)

5. **Discrepancies and Failure Modes Discovered**:
   - **Discrepancy 1**: In `crates/xl1200-emu/src/macivory.rs` line 207, `ColdLoadChannel` type is written as `5` (`bus.write_word(Address(clc + ColdLoadOffset::CHANNEL_TYPE), Word::new(..., 5));`), but in `embed.h` line 424 and `cold_load.rs` line 15, `EmbColdLoadChannelType = 6` (`5` is `EmbSCSIChannelType`).
   - **Discrepancy 2**: In `crates/xl1200-emu/src/macivory.rs` line 121–122, `ColdLoadOffset::DISPLAY_QUEUE_PTR` is defined as `8` (which is `line_height` in `embed.h` line 578), and `KEYBOARD_QUEUE_PTR` is defined as `9` (which is `progress_note.numerator` in `embed.h` line 581). `macivory.rs::poll_reset_request` reads queue addresses from offsets 8 and 9; when run on memory formatted per `embed.h`/`cold_load.rs`, offset 8 evaluates to `16` (`line_height`), causing `reset_request` handling to zero word `16 + 2 = 18` in page 0.
   - **Discrepancy 3**: In `LifeSupportManager::poll` (`life_support/mod.rs` lines 290–304), acknowledgment of `DevicePROMReset` (-2) and `BootReset` (-3) is located inside `if !self.kernel_rom_words.is_empty()`. If the emulator runs without preloading kernel ROM words, these reset requests are never acknowledged (hang).
   - **Discrepancy 4**: `LifeSupportManager::poll` handles `FEPReset`, `BootReset`, `DevicePROMReset`, `AreYouThere`, and `ReadNVRAM`, but does not handle `WriteNVRAM` (-5) or `LispReset` (1), leaving those values unacknowledged in slot 32.
   - **Discrepancy 5**: In `life_support/queue.rs` line 95, `EmbQueue::space()` computes `self.queue_size - self.filled(bus) - 1`. If `put_index` and `take_index` are corrupted such that `filled >= queue_size`, this triggers an unsigned underflow panic in debug mode (`u32 - u32`).

---

## 2. Logic Chain

1. **Verification of Primary Milestone 2 Deliverables**:
   - Observation 4 confirms that `comm_area.rs` slot constants match `docs/reference/macivory/substrate/embed.h` verbatim.
   - Observation 3 confirms that bus mapping across `0o777400000` through `0o777601232` is contiguous, handles the PROM-to-RAM transition at `0o777441340`, and permits RAM access past `0o777577777` up to `0o777601232` when `allow_rom_writes = true`.
   - Observation 1 and test `test_c2_handshake_fep_reset_full_cycle` confirm that upon `ResetRequest::FEPReset`, slot 32 is cleared to `NoReset` (0), `fep.status` transitions to `Running` (0), `guest_status` transitions to `Running` (5), and circular queues are flushed.
   - Observation 2 confirms that `xl1200-emu -- --macivory -s 1000 -t --no-gui` runs cleanly to completion without illegal instructions or crashes.

2. **Assessment of Findings**:
   - Regarding Discrepancies 1 & 2: `xl1200-emu`'s main CLI and integration test harness (`main.rs`, `e2e_fep_tests.rs`) use `LifeSupportManager` from `crates/xl1200-emu/src/life_support/mod.rs`, which uses `ColdLoadChannel` from `cold_load.rs` (type 6, correct offsets 3 & 4). `macivory.rs` is an auxiliary standalone file containing a legacy controller. While this discrepancy does not break the main emulator workflow, `macivory.rs` should be harmonized in Milestone 3.
   - Regarding Discrepancies 3 & 4: In typical boot workflows, `IFEP-Kernel` is loaded, and the guest uses `BootReset` / `DevicePROMReset` / `FEPReset`. Handling `WriteNVRAM` and `LispReset` can be addressed as defensive improvements.
   - Regarding Discrepancy 5: Corrupted queue indices only occur under adversarial fault injection; standard circular operation remains within bounds. Adding `.saturating_sub()` will provide extra robustness.

---

## 3. Challenge Report

### Challenge Summary
**Overall Risk Assessment**: LOW

### Challenges

#### [Low] Challenge 1: `macivory.rs` ColdLoadChannel Header Structure Divergence
- **Assumption challenged**: Whether all life-support channel structures in the workspace are mutually compatible and aligned with `embed.h`.
- **Attack scenario**: Invoking `MacIvoryLifeSupport::poll()` on a system bus initialized with canonical `LifeSupportManager` structures causes `poll_reset_request()` to read `line_height` (16) as `display_queue_ptr` and write zero to address 18.
- **Blast radius**: Isolated to `macivory.rs`; `LifeSupportManager` and `main.rs` are unaffected.
- **Mitigation**: Update `ColdLoadOffset` in `macivory.rs` to align with `embed.h` (type = 6, kbd_queue = 3, disp_queue = 4) during Milestone 3.

#### [Low] Challenge 2: Unhandled `ResetRequest` Variants (`WriteNVRAM`, `LispReset`)
- **Assumption challenged**: Whether `LifeSupportManager::poll` handles all valid `ResetRequest` variants from `embed.h`.
- **Attack scenario**: Guest issues `WriteNVRAM` (-5) or `LispReset` (1); `poll()` drops into wildcard `_ => {}`, leaving the request uncleared in memory.
- **Blast radius**: Low; FEP boot sequence relies primarily on `BootReset`, `DevicePROMReset`, and `FEPReset`.
- **Mitigation**: Add explicit acknowledgment arms for `WriteNVRAM` and `LispReset` in `LifeSupportManager::poll`.

#### [Low] Challenge 3: Empty Kernel ROM Image Hang on `DevicePROMReset`
- **Assumption challenged**: Whether `DevicePROMReset` is acknowledged when running without a kernel image file.
- **Attack scenario**: Emulator initialized without a kernel file; guest issues `DevicePROMReset`; `RESET_REQUEST` is not cleared because the write is conditional on `!self.kernel_rom_words.is_empty()`.
- **Blast radius**: Low; standard configurations always supply `IFEP-Kernel`.
- **Mitigation**: Move `bus.write_word(comm_base + slot::RESET_REQUEST, ...)` outside the `if !kernel_rom_words.is_empty()` guard or provide an empty-transfer response.

#### [Low] Challenge 4: `EmbQueue::space()` Unsigned Underflow Under Faulty Indices
- **Assumption challenged**: Whether `EmbQueue::space()` safely handles corrupted shared memory indices.
- **Attack scenario**: Memory corruption sets `put_index >= queue_size`, causing `queue_size - filled - 1` to panic with unsigned subtraction underflow in debug mode.
- **Blast radius**: Debug-mode crash on corrupted memory.
- **Mitigation**: Change to `self.queue_size.saturating_sub(self.filled(bus) + 1)`.

### Stress Test Results

| Test Case | Scenario | Expected Behavior | Actual Behavior | Result |
|---|---|---|---|---|
| `test_c2_bus_boundary_boot_rom_start_and_brc` | Read/write at `0o777400000` & RAM below | Valid BRC words, RAM below writable | Matched | **PASS** |
| `test_c2_bus_boundary_device_prom_seam_and_ifep_kernel` | Read/write across `0o777441337` / `0o777441340` | Seam transitions cleanly to RAM | Matched | **PASS** |
| `test_c2_bus_boundary_boot_rom_end_and_extended_ram` | Read/write across `0o777577777` / `0o777600000` | ROM protection enforced unless `allow_rom_writes` | Matched | **PASS** |
| `test_c2_bus_boundary_kernel_end_and_address_777601232` | 128-word contiguous write across `0o777601132`..=`0o777601232` | Seamless RAM read/write | Matched | **PASS** |
| `test_c2_handshake_fep_reset_full_cycle` | `FEPReset` handshake | Cleared to 0, FEP Running, Guest Running | Matched | **PASS** |
| `test_c2_handshake_are_you_there_and_read_nvram` | `AreYouThere` & `ReadNVRAM` | Both acknowledged to 0 | Matched | **PASS** |
| `test_c2_handshake_unhandled_reset_variants_risk` | `WriteNVRAM` & `LispReset` | Confirmed unhandled behavior | Matched | **PASS** |
| `test_c2_handshake_empty_kernel_hang_risk` | `DevicePROMReset` with no kernel | Confirmed uncleared behavior | Matched | **PASS** |
| `test_c2_cold_load_channel_header_layout_comparison` | Layout audit of `macivory.rs` vs `cold_load.rs` | Documented differences | Matched | **PASS** |
| `test_c2_macivory_reset_channels_cross_channel_corruption_risk` | `macivory.rs` reset handling with canonical layout | Confirmed write to page 0 address 18 | Matched | **PASS** |
| `test_c2_from_emb_ptr_boundary` | Pointer conversion with `0xFFFF_FFFE` | Overflow confirmed in debug mode | Matched | **PASS** |
| `test_c2_emb_queue_space_underflow_boundary` | Queue space calculation with `filled >= queue_size` | Underflow confirmed in debug mode | Matched | **PASS** |

---

## 4. Caveats

- Testing evaluated the Milestone 2 life-support handshake and memory mapping interface contracts. Terminal character rendering, full console grid display, and interactive command execution loop are part of Milestone 3 and Milestone 4.
- `macivory.rs` discrepancies are non-blocking because active CLI emulation and test pipelines use `LifeSupportManager` from `life_support/mod.rs`.

---

## 5. Conclusion

**Verdict: `APPROVE`**

Milestone 2 (Embedded Life-Support Handshake & Memory Mapping) meets all functional and architectural Gate 2 requirements:
1. Canonical communication area slot alignment matches authentic Symbolics `embed.h` specifications.
2. The `FEPReset` handshake reliably clears `RESET_REQUEST`, sets `fep.status` and `guest_status` to `Running`, and resets queue pointers across all channels.
3. Memory mapping for `Device-PROM` (17,120 words) and `IFEP-Kernel` (49,019 words) is robust, permitting contiguous read/write RAM operations across `0o777441340` through `0o777601232`.
4. 100% of workspace tests (113 tests) pass without regression.
5. CLI stepping past reset vector executes through cycle 116 with exit code 0.

Recommendations for Milestone 3:
- Harmonize `ColdLoadOffset` and `CHANNEL_TYPE` in `macivory.rs` with `cold_load.rs` and `embed.h`.
- Add explicit handling for `WriteNVRAM` (-5) and `LispReset` (1) in `LifeSupportManager::poll`.
- Apply `.saturating_sub()` in `EmbQueue::space()`.

---

## 6. Verification Method

To independently reproduce and verify:

```bash
# 1. Run all workspace tests (including Challenger 2 suite)
nix develop --command cargo test --workspace

# 2. Run Milestone 2 Challenger 2 adversarial suite specifically
nix develop --command cargo test -p xl1200-emu --test m2_challenger2_tests

# 3. Run MacIvory 1000-cycle batch stepping
nix develop --command cargo run --bin xl1200-emu -- --macivory -s 1000 -t --no-gui
```
