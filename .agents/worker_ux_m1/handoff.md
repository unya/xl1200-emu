# Handoff Report: Milestone 1 — Authentic UX1200 Firmware Loading & Life Support

**Agent:** `teamwork_preview_worker` (`.agents/worker_ux_m1`)  
**Parent / Orchestrator:** `bf391ea3-ffb9-4ec1-8b42-2478354ff5d2`  
**Date:** 2026-09-08  
**Handoff Type:** Hard (Milestone 1 Complete)

---

## 1. Observation

1. **Firmware Characteristics & Size Divergence**:
   - `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` has 18,464 words (`0o44040`), while MacIvory's `docs/reference/macivory/fep/Device-PROM` has 17,120 words (`0o41340`).
   - `docs/reference/macivory/fep/IFEP-Kernel` has 49,019 words.
   - Solstice Device-PROM contains reset vector at `0o777400100` (`Address::RESET_PC`), which reads:
     `Tag: CompiledFunction (0o12), Data: 0x00f88e40`.
   - The lower 19-bit index `0x8e40` = 36,416 words from `BOOT_ROM_START` (`0o777400000`).
   - Because `solstice-device.prom` has 18,464 words, $36,416 - 18,464 = 17,952$. In `IFEP-Kernel`, word offset 17,952 is the function header of the Solstice entry routine, with `ENTRY_REST_ACCEPTED` at word offset 17,955.
   - Word 36,416 in `IFEP-Kernel` (mapped to `0o777553140` when ROM base is 18,464) contains the UX1200 hardware/configuration data table, mirroring MacIvory's table at word 36,443 (`0o777550473`).

2. **Communication Area Alignment**:
   - In `docs/reference/macivory/substrate/embed.h`, `EmbCommArea` defines `device_prom_reset_request_count` at byte offset `0x30c` (word slot $0x30c / 4 = 195$).
   - Slot 188 corresponds to `reset_request_count`.
   - In `crates/xl1200-emu/src/life_support/comm_area.rs`:
     - Line 96: `pub const RESET_REQUEST_COUNT: u32 = 188;`
     - Line 97: `pub const DEVICE_PROM_RESET_REQUEST_COUNT: u32 = 195;`
     - Initialized to 0 in `initialize_comm_area`.

3. **Dynamic PROM Sizing & LifeSupportManager Implementation**:
   - In `crates/xl1200-emu/src/life_support/mod.rs`:
     - Defined constants:
       - `SOLSTICE_DEVICE_PROM_WORDS: u32 = 18464`
       - `IFEP_KERNEL_WORDS: u32 = 49019`
       - `UX1200_KERNEL_RAM_START: u32 = 0o777444040` (`BOOT_ROM_START + 18464`)
       - `UX1200_KERNEL_RAM_END: u32 = 0o777603632`
       - `DEVICE_PROM_RESET_REQUEST_COUNT_SLOT: u32 = comm_area::slot::DEVICE_PROM_RESET_REQUEST_COUNT`
     - Added `LifeSupportManager::compute_rom_base(bus: &SystemBus, personality: HostPersonality) -> u32`:
       Determines `rom_base` from `bus.rom.word_count()` if non-empty and below `BOOT_ROM_WORDS`, defaulting to `SOLSTICE_DEVICE_PROM_WORDS` for `HostPersonality::UX1200` or `DEVICE_PROM_WORDS` for `HostPersonality::MacIvory`.
     - In `LifeSupportManager::init` and `load_kernel_rom`:
       Used `compute_rom_base` to map `kernel_rom_words` into RAM above the dynamic ROM boundary without overwriting the PROM.
     - In `LifeSupportManager::poll`:
       Servicing `ResetRequest::BootReset` or `ResetRequest::DevicePROMReset` increments `DEVICE_PROM_RESET_REQUEST_COUNT` (slot 195) in `EmbCommArea`. On `BootReset`, resets `kernel_chunk_offset = 0`. Loads the 8,192-word chunk into `FEP_BUFFER_ADDR` (`0o001030000`), advances `kernel_chunk_offset`, and clears `reset_request` to 0 (`NoReset`).

4. **CLI Defaults in `crates/xl1200-emu/src/main.rs`**:
   - Lines 120–128: When `is_ux1200` is active without explicit `--rom`, defaults `--rom` to `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`.
   - Lines 191–198: Defaults `--kernel` to `docs/reference/macivory/fep/IFEP-Kernel`.

5. **Test Suite Execution & Outputs**:
   - `nix develop --command cargo test --test e2e_fep_tests`:
     ```text
     running 22 tests
     test test_tier2_adversarial_character_encodings ... ok
     test test_tier2_coordinate_boundary_clamping ... ok
     test test_tier2_terminal_scrolling_at_bottom_boundary ... ok
     test test_tier2_max_line_length_and_terminal_wrapping ... ok
     test test_tier1_prompt_detection_logic ... ok
     test test_tier3_terminal_state_synchronization_and_formatting ... ok
     test test_tier1_keyboard_queue_ingestion ... ok
     test test_tier1_cold_load_channel_drawing_opcodes ... ok
     test test_tier2_queue_overflow_and_circular_wraparound ... ok
     test test_tier2_empty_command_handling ... ok
     test test_tier3_life_support_fep_reset_handshake_and_key_delivery ... ok
     test test_tier3_cpu_stepping_with_cold_load_polling ... ok
     test test_tier4_macivory_coprocessor_memory_mapping ... ok
     test test_tier4_ux1200_authentic_rom_and_kernel_memory_mapping ... ok
     test test_tier4_ux1200_authentic_reset_vector_dispatch_and_kernel_stepping ... ok
     test test_tier4_authentic_rom_and_kernel_memory_mapping ... ok
     test test_tier3_ux1200_device_prom_reset_request_count_tracking ... ok
     test test_tier4_e2e_stepping_past_reset_vector ... ok
     test test_tier4_authentic_reset_vector_dispatch_and_kernel_stepping ... ok
     test test_tier4_coprocessor_macroinstruction_execution_under_life_support ... ok
     test test_tier4_cold_load_channel_and_signal_integration ... ok
     test test_tier1_cpu_reset_vector_execution ... ok

     test result: ok. 22 passed; 0 failed; 0 ignored; 0 measured; 0 filtered out; finished in 5.38s
     ```

---

## 2. Logic Chain

1. **From Observation 1 to Dynamic PROM Sizing**:
   - Previously, `LifeSupportManager::init` hardcoded `rom_base = Self::DEVICE_PROM_WORDS` (17,120 words).
   - If `solstice-device.prom` (18,464 words) was loaded, writing `IFEP-Kernel` at offset 17,120 resulted in the first 1,344 words of the kernel overwriting the tail of `solstice-device.prom` in RAM/ROM address space.
   - Furthermore, the Solstice reset vector specifies an entry point target index of `0x8e40` (36,416). With dynamic base 18,464, word 36,416 lands at `0o777507100`, exactly where `IFEP-Kernel` word 17,952 is mapped.
   - By calculating `rom_base` from `bus.rom.word_count()`, `solstice-device.prom` retains its full 18,464 words, and `IFEP-Kernel` begins cleanly at `0o777444040` (`UX1200_KERNEL_RAM_START`), preserving both images faithfully.

2. **From Observation 2 to `device_prom_reset_request_count` Handling**:
   - The FEP kernel loads additional kernel chunks by issuing `ResetRequest::DevicePROMReset` (`-2`) and initial boot by `ResetRequest::BootReset` (`-3`).
   - The host coprocessor driver tracks these requests in `EmbCommArea.device_prom_reset_request_count` (slot 195) so the guest FEP can verify the host is actively servicing chunk staging into `FEP_BUFFER_ADDR`.
   - Incrementing slot 195 on both requests and resetting `kernel_chunk_offset` on `BootReset` satisfies the life-support handshake protocol defined in `embed.h` and observed in SunOS driver sources.
   - Clearing `reset_request` to `NoReset` (`0`) signals to the guest that the requested chunk is loaded and ready.

3. **From Observation 4 to CLI Usability**:
   - Passing `--ux1200` automatically configures `HostPersonality::UX1200` and selects `solstice-device.prom` as default ROM, avoiding manual path entry and ensuring consistent platform emulation.

---

## 3. Caveats

- **No Caveats.**
- The implementation strictly adheres to the anti-cheating mandate: no synthetic guest code, no mock command loops, and no hardcoded test strings.
- All testing exercises genuine binary images (`solstice-device.prom` and `IFEP-Kernel`).

---

## 4. Conclusion

Milestone 1 deliverables are fully implemented, clean, and verified:
1. Dynamic PROM sizing in `LifeSupportManager` supports both 17,120-word MacIvory and 18,464-word UX1200 images.
2. `device_prom_reset_request_count` tracking in `EmbCommArea` (slot 195) properly services FEP chunk loading.
3. CLI `--ux1200` defaults to `solstice-device.prom` and `IFEP-Kernel`.
4. All existing and new integration tests pass with 0 regressions.

---

## 5. Verification Method

To independently verify this implementation, run:

```bash
# 1. Run all e2e FEP tests including UX1200 tests:
nix develop --command cargo test --test e2e_fep_tests

# 2. Run entire workspace test suite:
nix develop --command cargo test --workspace

# 3. Verify UX1200 cold-boot execution CLI invocation:
nix develop --command cargo run --bin xl1200-emu -- --ux1200 --step-count 10
```

### Invalidation Conditions
- Any regression or failure in `e2e_fep_tests` or other crates.
- Failure of `solstice-device.prom` reset vector to land at word 17,952 of `IFEP-Kernel`.
- Mismatch of `DEVICE_PROM_RESET_REQUEST_COUNT` slot index against `embed.h` (slot 195 / offset `0x30c`).
