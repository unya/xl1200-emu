# Handoff Report: Life Support & Cold Load Console Infrastructure for UX1200

**Author:** `teamwork_preview_explorer`  
**Working Directory:** `.agents/survey_ux_emu_life_support`  
**Date:** 2026-09-08  
**Report Artifact:** `/home/pl/projects/ivory/.agents/survey_ux_emu_life_support/life_support_report.md`

---

## 1. Observation

1. **Hardcoded Device PROM Size**:
   In `crates/xl1200-emu/src/life_support/mod.rs` lines 74–81 and 182–188:
   ```rust
   pub const DEVICE_PROM_WORDS: u32 = 17120;
   ...
   let rom_base = if bus.rom.word_count() == Self::DEVICE_PROM_WORDS as usize || personality == HostPersonality::MacIvory {
       Self::DEVICE_PROM_WORDS
   } else if bus.rom.word_count() > 0 && bus.rom.word_count() < Self::DEVICE_PROM_WORDS as usize {
       bus.rom.word_count() as u32
   } else {
       Self::DEVICE_PROM_WORDS
   };
   ```
   For `solstice-device.prom` (18,464 words / 92,322 bytes), `bus.rom.word_count()` is 18,464. Because `18464 > 17120` and `personality != MacIvory`, it hits the `else` branch returning `17120`. Consequently, `LifeSupportManager` writes `IFEP-Kernel` at `BOOT_ROM_START + 17120`, overwriting the top 1,344 words of `solstice-device.prom` and causing a sequencer halt (`DataType::Null` at cycle 8).

2. **Missing `device_prom_reset_request_count` in Shared Memory Layout**:
   In `genera-original/sun/sun-ux-support/src/embed.h` (line 316):
   ```c
   long device_prom_reset_request_count; /* Count of Boot and DevicePROM resets */
   ```
   Compiled 32-bit offset verification confirmed this field resides at word offset **328** (`0x148`) in `EmbCommArea`.
   In `genera-original/sun/sun-ux-support/src/ivory_life.c` (lines 238, 245):
   ```c
   case BootResetRequest:
     if (device_prom_rewind(EmbCommAreaPtr, unit) == 0) {
       EmbCommAreaPtr->reset_request = NoResetRequest;
       EmbCommAreaPtr->device_prom_reset_request_count++;
     }
     break;
   case DevicePROMResetRequest:
     if (device_prom_read(EmbCommAreaPtr, unit) == 0) {
       EmbCommAreaPtr->reset_request = NoResetRequest;
       EmbCommAreaPtr->device_prom_reset_request_count++;
     }
     break;
   ```
   In `crates/xl1200-emu/src/life_support/comm_area.rs`, `slot::*` defines slots 0 through 59, but lacks `slot::DEVICE_PROM_RESET_REQUEST_COUNT` (328) and `slot::RESET_REQUEST_COUNT` (317). In `life_support/mod.rs` line 291, `poll()` handles `DevicePROMReset` and `BootReset` without updating this counter.

3. **Reset Vector Duality & Kernel Offset Alignment**:
   In `solstice-device.prom`, word 64 (`0o777400100`) contains `0x00f88e40` (`tag=0o34 CompiledFunction`).
   - Word offset `0x8e40` = 36,416.
   - `36,416 = 18,464 (solstice-device.prom size) + 17,952`.
   - Inspection of `docs/reference/macivory/fep/IFEP-Kernel` at offset `0x8e40` (36,416) revealed the UX1200 platform table (words 36,416–36,442), directly preceding the MacIvory table at word 36,443 (`0xd13b - 17,120`).
   - If byte-swapped as a 16-bit physical bus value (analogous to `fep330/rom.dump`), `0x8e40` becomes `0x408e` (16,526), which points to authentic PROM resident code at `0o777440216` calling diagnostic vectors `0x00f80f02` and `0x00f83002`.

4. **Cold Load Console Stream Decoding & Keystrokes**:
   In `crates/xl1200-emu/src/life_support/cold_load.rs`:
   - Channel type 6 is initialized at `0o001012000` with `keyboard_queue` at offset 80 and `display_queue` at offset 200.
   - Drawing opcodes `clsoDrawChar` (0), `clsoSetCursorpos` (1), `clsoClearRestOfLine` (2), `clsoClearRestOfWindow` (3), `clsoDisplayLozengedString` (4), `clsoLozengedChar` (5), and `clsoBeep` (10) are handled by `process_display_word`.
   - In `symbolics_characters.h` / `autoboot.c`, character translations define `SK_Return = 0o215`, `SK_Line = 0o212`, `SK_Backspace = 0o210`, `SK_Rubout = 0o207` (whereas `cold_load.rs` maps Rubout to `0o177`).
   - In `autoboot.c`, keystroke injection verifies `fep_status == RunningFEPStatus`, queue space available, `!fep_busy`, and `!fep_error`.

5. **CLI Defaults in `main.rs`**:
   Lines 120–126 of `crates/xl1200-emu/src/main.rs`:
   ```rust
   let default_rom_str = if is_coprocessor {
       "docs/reference/macivory/fep/Device-PROM"
   } else {
       "ivory-fep-roms/fep330/rom.dump"
   };
   ```
   When `--ux1200` is specified without `--rom`, it selects `Device-PROM` instead of `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`.

---

## 2. Logic Chain

1. From Observation 1, because `solstice-device.prom` has 18,464 words while `Device-PROM` has 17,120 words, hardcoding `rom_base = 17,120` causes memory overlap where the FEP kernel overwrites the last 1,344 words of `solstice-device.prom`. Therefore, `rom_base` must be dynamically derived from `bus.rom.word_count()` (18,464).
2. From Observation 2, the SunOS diagnostic tools (`test.c`) and boot loader (`boot.c`) track PROM loading by asserting that `device_prom_reset_request_count` increments on each chunk handshake. Adding slot 328 to `comm_area.rs` and incrementing it on `BootReset` and `DevicePROMReset` in `LifeSupportManager::poll` is necessary for the Phase 1 diagnostic test harness to reflect authentic Sun-UX life support behavior.
3. From Observation 3, the reset vector in `solstice-device.prom` (`0x00f88e40`) links to the Solstice kernel table in `IFEP-Kernel` at offset 36,416 (`0x8e40`). Correctly mapping `solstice-device.prom` (18,464 words) and `IFEP-Kernel` allows the guest CPU to advance cleanly without hitting out-of-bounds or misaligned sequencer halts.
4. From Observation 4, `ColdLoadChannel` correctly decodes drawing commands into `TerminalState`. Keystroke injection from CLI (`--send-command`) and automated harnesses must check `!fep_busy` and `!fep_error` before pushing characters, matching the synchronization protocol in `autoboot.c`.
5. From Observation 5, `--ux1200` CLI execution requires setting the default ROM to `solstice-device.prom` to make `--ux1200` standalone and functional without requiring manual `--rom` flags.

---

## 3. Caveats

- **VME IRQ Contention**: The VME interrupt status register at `#x0A00000C` is documented in `docs/reference/ux1200-hardware-memory-map.md`, but deep VME DMA master cycle simulation is unnecessary for FEP cold load console interaction since FEP uses the shared memory polling protocol (`HOST_TO_GUEST_SIGNALS` / `GUEST_TO_HOST_SIGNALS`).
- **Lisp World Loading vs FEP Prompt**: This survey focused on booting past the reset vector into the interactive FEP prompt (`FEP> `). Loading full Genera 8.3 delivery worlds (`genera_8_3_ux_delivery.ilod`) requires subsequent virtual disk partition setup (`create-fep-partition.c`, `fepfs.c`).

---

## 4. Conclusion

The existing life-support infrastructure in `xl1200-emu` is well-architected and provides 90% of the primitives required for UX1200 coprocessor boot. The four critical implementation items are:
1. **Dynamic PROM sizing**: Calculate `rom_base = bus.rom.word_count()` so `solstice-device.prom` (18,464 words) is not truncated.
2. **`device_prom_reset_request_count`**: Expose slot 328 in `comm_area.rs` and increment on `BootReset` / `DevicePROMReset`.
3. **CLI defaults**: Default `--ux1200` to `solstice-device.prom`.
4. **Phased test harness**: Implement Phase 1 diagnostic probing (`test.c`), Phase 2 autoboot command execution (`autoboot.c`), and Phase 3 interactive streaming.

---

## 5. Verification Method

1. **Compile & Run Test Suite**:
   ```bash
   nix develop --command cargo test --workspace
   ```
2. **Verify Existing E2E FEP Tests**:
   ```bash
   nix develop --command cargo test --test e2e_fep_tests
   ```
3. **Inspect Detailed Survey Report**:
   ```bash
   cat /home/pl/projects/ivory/.agents/survey_ux_emu_life_support/life_support_report.md
   ```
4. **Invalidation Conditions**:
   - Any regression in existing MacIvory or XL1200 test cases (`cargo test`).
   - Any synthetic guest code or hardcoded prompt mock injected into tests (violates AGENTS.md anti-cheating invariant).
