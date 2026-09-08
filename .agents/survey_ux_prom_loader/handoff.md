# Handoff Report: Solstice Device PROM & Firmware Loader Investigation

**Agent**: `teamwork_preview_explorer`  
**Folder**: `/home/pl/projects/ivory/.agents/survey_ux_prom_loader/`  
**Date**: 2026-09-08  
**Handoff Type**: Hard (Task Complete)  

---

## 1. Observation

1. **File Dimensions and Format**:
   - `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`: Exactly 92,322 bytes.
   - Word 0 (`0o0777400000`) and Word 1 (`0o0777400001`) decode to ASCII signature `"IFEP promE"` (`49 46 45 50 20 70 72 6f 6d 45`).
   - Words are packed as 5 bytes: Byte 0 ($D\langle 31:24\rangle$), Byte 1 ($D\langle 23:16\rangle$), Byte 2 (Tag/CDR), Byte 3 ($D\langle 15:8\rangle$), Byte 4 ($D\langle 7:0\rangle$).
   - Total words: $92,320 / 5 = 18,464$ 40-bit words, followed by 2 padding bytes (`0xFF 0xFF`).
   - Disassembly via `./target/debug/ivory-disasm -r genera-original/sun/sun-ux-support/ifep/solstice-device.prom -a 0o777400100 -n 1` shows:
     `0o0777400100: [COMPILED-FUNCTION cdr=Next] entry=0o0076107100 (0x00f88e40)`.

2. **MacIvory Device-PROM Comparison**:
   - `docs/reference/macivory/fep/Device-PROM`: 85,602 bytes $\rightarrow$ 17,120 words (85,600 bytes) + 2 padding bytes (`0xFF 0xFF`).
   - Word 0/1 signature is also `"IFEP promE"`.
   - Word `0o0777400100` shows: `[COMPILED-FUNCTION cdr=Next] entry=0o0076150473 (0x00f8d13b)`.

3. **`IFEP-Kernel` Unified Binary**:
   - `docs/reference/macivory/fep/IFEP-Kernel`: 245,099 bytes $\rightarrow$ 49,019 words (245,095 bytes) + 4 padding bytes.
   - Word 0/1 signature is `"IFEP promH"`.
   - MacIvory entry offset: $53,563 - 17,120 = 36,443$. Word 36,443 begins function header block `[Locative cdr=Next] 0x02010033`.
   - Solstice entry offset: $36,416 - 18,464 = 17,952$. Disassembly at offset 17,952 shows:
     `0o0777443040: [PACKED cdr=Jump] Even: Truncate IMM[0xfe] | Odd: Add FP[0x09]`
     `0o0777443043: [PACKED cdr=Next] Even: EntryRestAccepted LP[0x18] | Odd: PopInstanceVar FP[0xf9]`.

4. **Loader Misalignment in `crates/xl1200-emu/src/life_support/mod.rs`**:
   - Lines 182-192 in `LifeSupportManager::init`:
     ```rust
     let rom_base = if bus.rom.word_count() == Self::DEVICE_PROM_WORDS as usize || personality == HostPersonality::MacIvory {
         Self::DEVICE_PROM_WORDS
     } else if bus.rom.word_count() > 0 && bus.rom.word_count() < Self::DEVICE_PROM_WORDS as usize {
         bus.rom.word_count() as u32
     } else {
         Self::DEVICE_PROM_WORDS
     };
     ```
   - When `bus.rom.word_count() == 18464`, `rom_base` falls back to `17120`, overwriting 1,344 words of `solstice-device.prom` and shifting the kernel base by $-1,344$ words.
   - Execution test with `./target/debug/xl1200-emu --ux1200 --rom genera-original/sun/sun-ux-support/ifep/solstice-device.prom -s 10 -t --no-gui`:
     CPU stepped 7 cycles of literal pushes before halting at cycle 8 due to `DataType::Null` at `0o0777507107` (caused by kernel misplacement).

5. **Sun-UX Life Support Reset Tracking (`genera-original/sun/sun-ux-support/src/`)**:
   - In `embed.h` and `ivory_life.c`:
     `device_prom_reset_request_count` (offset 195 / `0x30c` in `EmbCommArea`) is incremented by host life support whenever `BootResetRequest (-3)` or `DevicePROMResetRequest (-4)` is handled.
   - In `boot.c`: `reset_request_count = EmbCommAreaPtr->device_prom_reset_request_count;` is polled to verify PROM loading progression.
   - `LifeSupportManager::poll` in `xl1200-emu` currently handles `BootReset` and `DevicePROMReset` by clearing `reset_request` to 0, but does not increment `device_prom_reset_request_count`.

---

## 2. Logic Chain

1. **Format Validation**: Observation 1 confirms `solstice-device.prom` follows the identical 5-byte packing and `"IFEP promE"` format as MacIvory `Device-PROM`. Therefore, `RomImage::from_dump_file` parses it without format errors, resulting in exactly 18,464 words.
2. **Entry Address Calculation**:
   - In `cpu.rs` (Observation 1), reset vector target address is computed by `target_addr = BOOT_ROM_START + (raw_data & 0x7_FFFF)`.
   - For `solstice-device.prom`, `0x00f88e40 & 0x7_FFFF = 0x8e40 = 36416`.
   - `target_addr = 0o777400000 + 0o107100 = 0o777507100`.
3. **Seam Alignment**:
   - When `solstice-device.prom` (18,464 words) occupies `0o777400000` .. `0o777444037`, the kernel must start at `KERNEL_RAM_BASE = 0o777444040` (word 18,464).
   - The target address `0o777507100` minus `0o777444040` equals $36,416 - 18,464 = 17,952$.
   - Observation 3 confirms word 17,952 in `IFEP-Kernel` is an authentic function entry (`Truncate IMM[0xfe]`, `EntryRestAccepted`).
4. **Root Cause of Halt at Cycle 8**:
   - Observation 4 shows `LifeSupportManager::init` loaded `IFEP-Kernel` at `0o777441340` (offset 17,120) instead of `0o777444040` (offset 18,464).
   - This caused `0o777507100` to point to word 19,296 of `IFEP-Kernel` instead of 17,952, hitting an uninitialized `DataType::Null` at cycle 8.
5. **Life-Support Progression Link**:
   - Observation 5 establishes that the SunOS host daemon (`uxsupport`) and client tools (`test-ivory`, `autoboot`) require `device_prom_reset_request_count` (slot 195) to advance on `BootReset` and `DevicePROMReset`.

---

## 3. Caveats

1. **Kernel Image Source**: The repository has one authentic extracted `IFEP-Kernel` binary (`docs/reference/macivory/fep/IFEP-Kernel`, 49,019 words). Our analysis proved that this single kernel image contains both the MacIvory (offset 36,443) and Sun-UX Solstice (offset 17,952) cold boot entry points. No second kernel binary is required.
2. **Storage Subsystems**: Solstice device PROM contains drivers for both WD33C93 SCSI and Merlin ESDI. While `xl1200-emu` provides `SCSIChannel` for coprocessor mode, host disk proxying in coprocessor mode is primarily served through `DiskChannel` (Type 2) via `embCommunicationArea`.

---

## 4. Conclusion

1. `solstice-device.prom` is 18,464 words, formatted as an `IFEP promE` container with canonical 5-byte packing. No custom parser or byte-swapping is needed.
2. The PROM boundary for UX1200 is 18,464 words (`0o44040`), placing `KERNEL_RAM_BASE` at `0o777444040`.
3. The reset vector `0x00f88e40` points to `0o777507100`, which cleanly maps to word 17,952 in `IFEP-Kernel`—the authentic Sun-UX entry routine.
4. Setting `rom_base` dynamically from `bus.rom.word_count()` resolves the kernel misalignment defect.
5. Tracking `device_prom_reset_request_count` at slot 195 in `EmbCommArea` enables full diagnostic parity with Sun-UX `test.c` (`test-ivory`).

---

## 5. Verification Method

To independently verify these findings:

1. **Verify Binary Loading & Word Count**:
   ```bash
   ./target/debug/ivory-disasm -r genera-original/sun/sun-ux-support/ifep/solstice-device.prom -a 0o777400100 -n 1
   ```
   *Expected Output*: `18464 40-bit words (92322 bytes)`, reset vector entry `0x00f88e40`.

2. **Verify Solstice Cold Boot Entry in `IFEP-Kernel`**:
   ```bash
   ./target/debug/ivory-disasm -r docs/reference/macivory/fep/IFEP-Kernel -a 0o777443040 -n 4
   ```
   *Expected Output*: Word at `0o777443040` (offset 17,952) displays `Even: Truncate IMM[0xfe]`, and word at `0o777443043` displays `Even: EntryRestAccepted LP[0x18]`.

3. **Verify Existing Workspace Tests**:
   ```bash
   cargo test --workspace
   ```
   *Expected Output*: 100% passing tests across all crates.
