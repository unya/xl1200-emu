# Handoff Report: UX1200 Early Halt Resolution (Cycle 19-20 at 0o777553163)

**Author/Agent**: Explorer 2 (`teamwork_preview_explorer`)  
**Assigned Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_v6_ux_halt`  
**Handoff Type**: Hard Handoff (Investigation Complete)  
**Date**: 2026-09-08  
**Recipient**: Parent Agent (`42270162-9396-4973-a9e7-dde6e0be069e`)

---

## 1. Observation

1. **CPU Sequencer Halt at Cycle 20 (`crates/xl1200-emu/src/cpu.rs:362-366`)**:
   Verbatim error:
   `"Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC Pc { address: Address(0o0777553163), phase: Even }"`
   At `crates/xl1200-emu/src/cpu.rs:362-366`:
   ```rust
   if word.tag() == DataType::Null {
       self.state.halted = true;
       return Err(format!("Sequencer error: instruction fetch encountered uninitialized DataType::Null at PC {:?}", pc));
   }
   ```

2. **Reset Vector Calculation in `cpu.rs:117-124`**:
   At `crates/xl1200-emu/src/cpu.rs:117-124`:
   ```rust
   // For Solstice Device-PROM (18,464 words), the reset vector offset (0x8e40 = 36,416)
   // is relative to the IFEP-Kernel base loaded above Device-PROM.
   let target_addr = if bus.rom.word_count() == crate::life_support::LifeSupportManager::SOLSTICE_DEVICE_PROM_WORDS as usize {
       Address::BOOT_ROM_START + (bus.rom.word_count() as u32) + target_idx
   } else {
       Address::BOOT_ROM_START + target_idx
   };
   self.state.pc = Pc::new(target_addr, Phase::Even);
   ```
   Word at `Address::RESET_PC` (`0o777400100`) in `solstice-device.prom`:
   `[COMPILED-FUNCTION cdr=Next] entry=0o0076107100 (0x00f88e40)`
   `target_idx = 0x8e40 = 36,416`.
   Calculation: `Address::BOOT_ROM_START (0o777400000) + 18,464 + 36,416 = Address(0o777553140)`.

3. **Memory Contents at `0o777553140` in `IFEP-Kernel`**:
   `solstice-device.prom` spans `0o777400000..0o777444037` (18,464 words).
   `IFEP-Kernel` is mapped starting at `0o777444040`.
   Address `0o777553140` corresponds to word index `0o777553140 - 0o777444040 = 0o107100 = 36,416` within `IFEP-Kernel`.
   Disassembly of `docs/reference/macivory/fep/IFEP-Kernel` from word 36,416:
   - Word 36,416 (`0o777553140`): `[SmallRatio cdr=Next] 0x00000000`
   - Word 36,417 (`0o777553141`): `[MonitorForward cdr=Next] 0x00000000`
   - Word 36,418 (`0o777553142`): `[GenericFunction cdr=Next] 0x00000000`
   - ...
   - Word 36,434 (`0o777553162`): `[BigRatio cdr=Next] 0x00000000` (Cycle 19)
   - Word 36,435 (`0o777553163`): `[Null cdr=Next] 0x1106f9d8` (Cycle 20 - Halt)

4. **Ivory Architecture Instruction Decode Invariant (`AGENTS.md § 5` & `cpu.rs:360-390`)**:
   Tags `< 0o60` that are not Calls (`0o50..=0o57`) are immediate fullword literals:
   The CPU pushes the 40-bit word to TOS and advances sequentially by 1 word:
   `self.state.pc = Pc::new(current_pc.address + 1, Phase::Even)`.

5. **Sun-UX Boot Protocol (`genera-original/sun/sun-ux-support/src/boot.c:165-179`)**:
   ```c
   reset_request_count = EmbCommAreaPtr->device_prom_reset_request_count;
   if (ioctl(ivory_fd, IVORYINIT, 0) == -1) {
       perror("IVORYINIT");
       return(-1);
   }
   ```
   Host checks `device_prom_reset_request_count` as Ivory Boot ROM posts `BootResetRequest` and `DevicePROMResetRequest` to copy `solstice-device.prom` into memory.

6. **Genera 8.3 Ivory Substrate (`genera-original/sys.sct/i-sys/sysdf1.lisp`)**:
   Line 139:
   `(DEFSYSCONSTANT %INIT-PC (VMA=PMA #o777400100)) ;dtp-even-pc`
   `(DEFSYSCONSTANT %INIT-SP (VMA=PMA 10000))`
   Line 155:
   `(DEFINE-MAGIC-LOCATIONS (BOOT-COMMUNICATION-AREA :PHYSICAL-ADDRESS 777400000 :SIZE 100))`

7. **ROM Header Anatomy**:
   - `Device-PROM` (17,120 words): Header `[HeaderForward] 0x49465020 ("IFP ")`, `0x70726d45 ("prmE")`. Reset vector: `0x00f8d13b` (`0xd13b = 53,563 = 17,120 + 36,443`).
   - `solstice-device.prom` (18,464 words): Header `[HeaderForward] 0x49465020 ("IFP ")`, `0x70726d45 ("prmE")`. Reset vector: `0x00f88e40` (`0x8e40 = 36,416`).
   - `IFEP-Kernel` (49,019 words): Header `[HeaderForward] 0x49465020 ("IFP ")`, `0x70726d48 ("prmH")`.

---

## 2. Logic Chain

1. **Observation 2** shows that `cpu.rs` initializes PC to `0o777553140` by adding `18,464` (the PROM word count) to `36,416` (`target_idx`).
2. **Observation 3** shows that `0o777553140` maps directly to word index 36,416 of `IFEP-Kernel`, which is a static table of Lisp type descriptors (`SmallRatio`, `MonitorForward`, etc.) with null payloads.
3. **Observation 4** shows that when an Ivory CPU encounters words with tag `< 0o60` (non-calls), it pushes them to TOS as immediate constants and advances sequentially to the next word.
4. From steps 2 and 3, in cycles 1 through 19, the CPU executed 19 consecutive literal push operations, stepping from `0o777553140` through `0o777553162`.
5. At cycle 19, the CPU fetched and pushed `BigRatio` at `0o777553162`, incrementing `PC` to `0o777553163`.
6. At cycle 20, the CPU fetched `0o777553163`, which holds `[Null cdr=Next] 0x1106f9d8` (`DataType::Null`).
7. **Observation 1** proves that `cpu.rs:363` triggers an immediate sequencer halt whenever an instruction fetch encounters `DataType::Null`. This directly accounts for the halt at cycle 20.
8. **Observation 7** proves that `solstice-device.prom` is a driver PROM (`promE`) compiled for Sun-UX / Merlin, whereas `IFEP-Kernel` is a kernel PROM (`promH`) compiled for MacIvory. The address `0x00f88e40` in `solstice-device.prom` is a virtual Boot ROM routine pointer (`0x00f8` prefix, 19-bit offset relative to `BOOT_ROM_START`).
9. Adding the PROM size (18,464) to `target_idx` (36,416) in `cpu.rs` was a double-offset calculation error that resulted in jumping to `54,880` (`0o777553140`), directly in the type table.

---

## 3. Caveats

- **Read-Only Scope**: This investigation did not modify emulator source code or run live patches, per Explorer constraints.
- **Solstice Kernel Binary**: The Genera distribution contains `genera-original/sys.sct/ifep/i328-kernel.fep` (49,408 words), which is the authentic Genera 8.3 FEP kernel, whereas `docs/reference/macivory/fep/IFEP-Kernel` is a MacIvory-specific extraction. Testing with `i328-kernel.fep` will be necessary during implementation.
- No other caveats.

---

## 4. Conclusion

1. **Exact Root Cause**: The early halt at cycle 20 (`0o777553163`) is caused by `cpu.rs:119-123` erroneously adding `bus.rom.word_count()` (18,464) to `target_idx` (`0x8e40` = 36,416). This set the CPU PC to `0o777553140`, which is word 36,416 inside `IFEP-Kernel`—a static data descriptor table. The CPU pushed 19 constants to TOS and halted on the uninitialized `DataType::Null` at cycle 20.
2. **Architectural Remediation**:
   - In `crates/xl1200-emu/src/cpu.rs`, eliminate the erroneous `+ (bus.rom.word_count() as u32)` addition. Virtual Boot ROM routine pointers with prefix `0x00f8` always represent an offset relative to `BOOT_ROM_START` (`0o777400000`).
   - For `--ux1200`, ensure driver PROM entry points and kernel mappings align with authentic Sun-UX / Merlin conventions rather than cross-wiring MacIvory binary offsets.

---

## 5. Verification Method

To independently verify the observations and findings:

1. **Verify Disassembly of Type Descriptor Table at Word 36,416 in `IFEP-Kernel`**:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- --rom docs/reference/macivory/fep/IFEP-Kernel -a 0o777507100 -n 24
   ```
   Confirm that word 0 (`36,416`) is `SmallRatio`, word 18 (`36,434`) is `BigRatio`, and word 19 (`36,435`) is `Null`.

2. **Verify Reset Vector in `solstice-device.prom`**:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- --rom genera-original/sun/sun-ux-support/ifep/solstice-device.prom -a 0o777400100 -n 1
   ```
   Confirm that word `0o777400100` is `[COMPILED-FUNCTION cdr=Next] entry=0o0076107100 (0x00f88e40)`.

3. **Verify Header of `solstice-device.prom` vs `Device-PROM`**:
   ```bash
   nix develop --command cargo run --bin ivory-disasm -- --rom genera-original/sun/sun-ux-support/ifep/solstice-device.prom -a 0o777400000 -n 2
   nix develop --command cargo run --bin ivory-disasm -- --rom docs/reference/macivory/fep/Device-PROM -a 0o777400000 -n 2
   ```
   Confirm that both start with `IFP ` and `prmE`.

