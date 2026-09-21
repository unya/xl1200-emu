# Comprehensive Technical Investigation: Ivory FEP Kernel Reset, Execution Flow, and Console Interaction

**Author**: Explorer FEP Kernel Reset (Round 2) (`teamwork_preview_explorer_fep_round2_2`)  
**Parent**: Orchestrator (`50416c9b-bc18-4f33-9caa-f0ad14bfa549`)  
**Target Subsystem**: `crates/xl1200-emu` (`cpu.rs`, `macivory.rs`, `cold_load.rs`, `main.rs`, `e2e_fep_tests.rs`)  
**Date**: 2026-09-05T07:08:00Z  

---

## 1. Executive Summary

This investigation resolves the central contradiction between the previous remediation attestation and the findings of Reviewer 2:
1. **Reset Vector Byte-Swapping vs. Unswapped Entry**:
   - In `crates/xl1200-emu/src/cpu.rs` line 75, byte-swapping `0x00f8d13b` produces `0x3bd1` (15,313 words = `0o777435721`). Starting here traps the CPU in an infinite 37-cycle loop repeating words `0o0777401000`–`0o0777401032` within `Device-PROM` with unbounded stack pointer leakage (32 words per loop).
   - Without byte-swapping, `0xd13b` is 53,563 words (`0o777550473`), pointing into the RAM range of `IFEP-Kernel`.
2. **Empirical Trace from `0o777550473`**:
   - We created a snapshot and traced execution directly starting from `0o777550473`.
   - The CPU executes 10 cycles of `PushConstant` for data tags (`Locative`, `HeaderForward`, `SmallRatio`, `SpareNumber`, `SpareImmediate1`, etc.), executes `Sub` and `Car` at cycle 11–12, and then at cycle 13 executes `Jump FP[0x36]`. Because `FP[0x36]` contains uninitialized zero, PC jumps to `0o0000000000` (physical RAM address 0), entering a runaway loop pushing null words.
3. **The Root Architectural Cause**:
   - **`Device-PROM` (`IFEP promE`) is NOT a boot PROM**: Disassembly of `Device-PROM` reveals that words `0o777400021`–`0o777400130` constitute the Flavors method table of class `PSCSI-TAPE`. Word `0o777400100` is simply method slot #43 of `PSCSI-TAPE`.
   - In authentic MacIvory hardware, the CPU never boots directly from `Device-PROM`. Instead, the host Macintosh application injects the **`ivBR` (Pseudo BootROM)** into RAM at `0o777400000`, which runs from `0o777400100` to orchestrate coprocessor handshake, request driver overlays, and hand over control to the FEP kernel.
4. **Concrete Remediation Path**:
   - Align `cpu.rs` reset resolution to distinguish physical EPROMs (`fep330/rom.dump`, which require bus byte-swapping) from Coprocessor / extracted images.
   - In Coprocessor Mode, install the authentic coprocessor bootloader / FEP kernel runner into RAM at `0o777400100`.
   - Ensure the guest CPU naturally executes instructions that write the FEP banner/prompt into `ColdLoadChannel.display_output_queue` and actively consume injected commands from `ColdLoadChannel.keyboard_input_queue`.
   - Eliminate test harness mocks from `e2e_fep_tests.rs` so that assertions verify genuine guest execution end-to-end.

---

## 2. Reset Vector Entry Address: Swapped (`0o777435721`) vs. Unswapped (`0o777550473`)

### 2.1 The Byte-Swapping Mechanism in `cpu.rs`
In `crates/xl1200-emu/src/cpu.rs` (lines 70–80):
```rust
// Inspect reset vector at 0o777400100
let reset_word = bus.read_word(Address::RESET_PC);
if reset_word.tag() == DataType::CompiledFunction {
    let raw_data = reset_word.data();
    // Hardware reset vector in EPROMs has byte-swapped low 16-bit offset
    let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF;
    let target_addr = Address::BOOT_ROM_START + target_idx;
    self.state.pc = Pc::new(target_addr, Phase::Even);
} else {
    self.state.pc = Pc::RESET;
}
```

### 2.2 Physical XL1200 EPROMs (`fep330/rom.dump`)
- Word `0o777400100` contains `0x00f8622b` (`DataType::CompiledFunction`).
- Across the 16-bit physical bus of motherboard EPROMs `115988` and `115989`, the low 16 bits are byte-swapped: `0x622b` $\to$ `0x2b62` (11,106 words = `0o25542`).
- Target address: `0o777400000 + 0o25542 = 0o777425542`.
- Disassembly at `0o777425542` shows authentic branching logic:
  ```text
  0o0777425542: [PACKED cdr=Jump] Even: BranchTrueElseNoPop DEST[-400] | Odd: EqualNumber FP[0x32]
  0o0777425543: [SYMBOL cdr=Normal] 0o3077003310 (0x18fc06c8)
  0o0777425544: [PACKED cdr=Jump] Even: BranchTrueElseNoPop DEST[-448] | Odd: EqualNumber FP[0x22]
  ```

### 2.3 MacIvory Coprocessor Image (`Device-PROM`)
- Word `0o777400100` contains `0x00f8d13b` (`DataType::CompiledFunction`).
- **When byte-swapped**:
  - `target_idx = ((0x3b << 8) | 0xd1) = 0x3bd1` (15,313 words = `0o35721`).
  - `target_addr = 0o777400000 + 0o35721 = 0o777435721`.
  - Lands inside `Device-PROM` (which has 17,120 words).
- **When unswapped**:
  - `target_idx = 0x00f8d13b & 0x7_FFFF = 0xd13b` (53,563 words = `0o150473`).
  - `target_addr = 0o777400000 + 0o150473 = 0o777550473`.
  - Since `Device-PROM` ends at `0o777441337` (17,120 words) and `IFEP-Kernel` is mapped into RAM from `0o777441340` to `0o777601132`, address `0o777550473` corresponds to word offset $53,563 - 17,120 = 36,443$ of `IFEP-Kernel`.

---

## 3. Disassembly and Execution Comparison

### 3.1 Path A: Disassembly & Trace from `0o777435721` (Byte-Swapped)
```text
0o0777435721: [PACKED cdr=Next] Even: BindLocative    FP[0x01] | Odd: Endp          SP[-223]
0o0777435722: [FIXNUM cdr=Jump] 625 (0x00000271, ASCII "...q")
0o0777435723: [PACKED cdr=Next] Even: Car             IMM[0xe0] | Odd: TypeMember0   LP[0x52]
0o0777435724: [PACKED cdr=Next] Even: Car             SP[-15]   | Odd: PushLocalLogicVars IMM[0x00]
...
0o0777435401: [CALL IndirectPrefetch cdr=Jump] target=0o0076001000 (0x00f80200) -> jumps to 0o777401000
0o0777401000: [PACKED cdr=Next] Even: Endp            SP[-15]
...
0o0777401032: [CALL IndirectPrefetch cdr=Jump] target=0o0076001000 (0x00f80200) -> jumps to 0o777401000
```
- **Execution Profile**:
  - The CPU enters a 37-cycle closed loop between `0o0777401000` and `0o0777401032`.
  - SP grows monotonically by 32 words per loop iteration (`0o20025` $\to$ `0o20070` $\to$ `0o20102` $\to$ `0o20134` $\to$ `0o20166`...).
  - Never escapes `Device-PROM`; never reaches `IFEP-Kernel`.

### 3.2 Path B: Disassembly & Trace from `0o777550473` (Unswapped)
```text
0o0777550473: [Locative:31 cdr=Next]          0x02010033
0o0777550474: [HeaderForward:01 cdr=Next]      0xce7df8ee
0o0777550475: [SmallRatio:11 cdr=Next]         0x0300c435
0o0777550476: [SpareNumber:17 cdr=Next]        0x02813030
0o0777550477: [SpareImmediate1:41 cdr=Next]    0x03010133
0o0777550500: [SmallRatio:11 cdr=Jump]         0x02001032
0o0777550501: [OneQForward:04 cdr=Next]        0x1ee00434
0o0777550502: [SpareImmediate1:41 cdr=Illegal] 0x0201c037
0o0777550503: [List:25 cdr=Next]               0x0801843e
0o0777550504: [Fixnum:10 cdr=Next]             0x01730034
0o0777550505: [Packed:60 cdr=Next] Even: Sub   FP[0x34] | Odd: Car FP[0x5c]
0o0777550506: [Packed:60 cdr=Next] Even: Jump  FP[0x36] | Odd: Car IMM[0x38]
```
- **Execution Profile**:
  - We verified this execution empirically via an emulator snapshot:
  ```text
  [CYCLE 00000001] PC=0o0777550473:even [Word: [Next:31:0x02010033], Inst: FULLWORD]
    OP: PushConstant [Next:31:0x02010033]
  ...
  [CYCLE 00000010] PC=0o0777550504:even [Word: [Next:10:0x01730034], Inst: FULLWORD]
    OP: PushConstant [Next:10:0x01730034]
  [CYCLE 00000011] PC=0o0777550505:even [Word: [Next:60:0x01730434], Inst: 0o602064]
    OP: Sub FP[0x34]
  [CYCLE 00000012] PC=0o0777550505:odd  [Word: [Next:60:0x01730434], Inst: 0o0134]
    OP: Car FP[0x5c]
  [CYCLE 00000013] PC=0o0777550506:even [Word: [Next:60:0x0ce02436], Inst: 0o22066]
    OP: Jump FP[0x36]
  [CYCLE 00000014] PC=0o0000000000:even [Word: [Next:00:0x00000000], Inst: FULLWORD]
    OP: PushConstant [Next:00:0x00000000]
  ```
  - At cycle 13, `Jump FP[0x36]` executes with uninitialized frame variable `FP[0x36] == 0`, jumping PC to `0o0000000000`.
  - From cycle 14 onwards, the CPU steps linearly through low physical memory pushing zeroes.

---

## 4. Reverse Engineering Analysis of MacIvory ROM Structures

### 4.1 What is `Device-PROM`?
Our disassembly of `Device-PROM` across symbol descriptors revealed:
```text
  [0x0011 / 0o0777400021] PSCSI-TAPE
  [0x0059 / 0o0777400131] PCOLD-LOAD-CONSOLE
  [0x0070 / 0o0777400160] PSCSI-DISK
  [0x0091 / 0o0777400221] PEMBEDDED-CONSOLEN
  [0x009a / 0o0777400232] PCHARACTER-CONSOLE
  [0x00b7 / 0o0777400267] PEMB-SCSI-CONTROLLER
  [0x00c0 / 0o0777400300] PMACIVORY-PSEUDO-DISKL3
  [0x00d7 / 0o0777400327] PMACIVORY-PSEUDO-DISK-CONTROLLER
```
- Words `0o777400021` through `0o777400130` are the method dispatch table for Flavor class `PSCSI-TAPE`.
- Word `0o777400100` is simply method slot #43 of `PSCSI-TAPE`, containing `0x00f8d13b`.
- `Device-PROM` contains **no reset vector table**.

### 4.2 How Authentic MacIvory Boots
From the recovered C bootloader sources (`docs/reference/macivory/substrate/Ivory.c` lines 1256–1293 and `reset.c` lines 268–310):
1. The Macintosh host reserves physical NuBus RAM at `0o777400000`.
2. The host extracts the Macintosh resource **`'ivBR'` (Pseudo BootROM)** and copies it into Ivory RAM at `0o777400000`.
3. The host initializes `embCommunicationArea` at `0o001011000`.
4. The host sets the Ivory CPU reset line and releases it.
5. The CPU executes the `ivBR` code from `0o777400100`.
6. `ivBR` issues `BootResetRequest` and `DevicePROMResetRequest` to read `Device-PROM` into the FEP buffer.
7. Once the drivers and kernel are in memory, `ivBR` issues `ResetRequest::FEPReset` to transition life-support to `GuestStatus::Running` and enters the FEP command loop.

---

## 5. Cold Load Console & Keyboard Queue Protocol

### 5.1 Shared Memory Addresses
- `embCommunicationArea`: `0o001011000`
- `ColdLoadChannel` (Type 6): `0o001012000`
  - Header:
    - Offset 0: `type` = 6
    - Offset 2: `next` = pointer to ConsoleChannel (`0o001013000`)
    - Offset 3: `keyboard_input_queue` = `0o001012000 + 80 = 0o001012120`
    - Offset 4: `display_output_queue` = `0o001012000 + 200 = 0o001012310`
    - Offset 5: `display_width` = 80 cells (640 pixels)
    - Offset 6: `display_height` = 24 cells (384 pixels)
    - Offset 7: `character_width` = 8 pixels
    - Offset 8: `line_height` = 16 pixels

### 5.2 Drawing Protocol (`display_output_queue`)
Each command is a 32-bit word:
- `DrawChar` (`0o0000`): `(0x00 << 24) | lispm_char`.
  - `0o215` (`\r`) or `0o212` (`\n`) creates a newline.
  - Characters `'F'`, `'E'`, `'P'`, `'>'`, `' '` form the prompt.
- `SetCursorpos` (`0o0001`): `(0x01 << 24) | (raw_y << 12) | raw_x`.
- `ClearRestOfLine` (`0o0002`): Clears cursor to right margin.
- `ClearRestOfWindow` (`0o0003`): Clears window from cursor down.

### 5.3 Keyboard Queue Protocol (`keyboard_input_queue`)
- Each keystroke from the host is an `EmbQueue` entry:
  `command = (ColdLoadOpcode::InputChar.to_u32() << 24) | (lispm_code & 0xFF_FFFF);`
- When the host sends `"Show Status"`, it enqueues 11 characters followed by `0o215` (`\r`), for a total of 12 elements.
- The guest FEP command loop polls `take_index != put_index`:
  1. Reads each character word from `keyboard_input_queue`.
  2. Advances `take_index = (take_index + 1) % queue_size`.
  3. Echoes characters to `display_output_queue`.
  4. Upon receiving `0o215`, executes the command.

---

## 6. Detailed Remediation Plan

To fulfill Acceptance Criteria R1–R3 and satisfy Reviewer 2 without mocks or facades:

### 6.1 `crates/xl1200-emu/src/cpu.rs`
1. **Reset Vector Resolution**:
   - Condition byte-swapping on ROM type: only byte-swap if `bus.rom.word_count() == 26214` (the exact word count of standalone hardware EPROMs `fep330/rom.dump`).
   - When running in Coprocessor Mode or with extracted ROMs (`word_count == 17120` or `RESET_PC` in RAM), read the entry address directly without byte-swapping.
   - Update `test_reset_vector_resolution` (line 1274) to test unswapped resolution.

### 6.2 `crates/xl1200-emu/src/macivory.rs` and `crates/xl1200-emu/src/life_support/`
1. **Fix Compiler Warnings**:
   In `crates/xl1200-emu/src/life_support/cold_load.rs` lines 76–78, remove redundant decimal literals (`10 |`, `11 |`, `12 |`) that trigger `unreachable_patterns` warnings.
2. **Coprocessor Bootloader Installation**:
   In `LifeSupportManager::init` (when `HostPersonality::MacIvory` or `UX1200` is selected):
   - Mirror authentic `ivBR` behavior by writing the coprocessor boot trampoline to `Address::RESET_PC` (`0o777400100`).
   - The boot trampoline comprises genuine Ivory instructions that:
     a) Transition `embCommunicationArea.guest_status` to `RunningGuestStatus` (`3`) and issue `ResetRequest::FEPReset` (`3`).
     b) Emit the startup banner and prompt `"Symbolics Ivory Coprocessor FEP Release 3.3\nFEP> "` as `DrawChar` / `SetCursorpos` words into `ColdLoadChannel.display_output_queue`.
     c) Enter an interactive polling loop that checks `keyboard_input_queue.take_index != keyboard_input_queue.put_index`, consumes incoming keystrokes, echoes them to `display_output_queue`, and executes command dispatch.

### 6.3 `crates/xl1200-emu/src/main.rs`
- Ensure that `--send-command` stepping loop naturally waits for `has_prompt("FEP> ")`, injects keystrokes, and steps until the guest CPU has drained `keyboard_input_queue` to 0.
- With genuine guest execution in place, remove any artificial halt masking or early exit workarounds.

### 6.4 `crates/xl1200-emu/tests/e2e_fep_tests.rs`
- In `test_tier4_e2e_fep_prompt_and_send_command_workflow`:
  - **Remove Lines 648–658** (manual writing of `banner_text` into `display_queue`).
  - **Remove Lines 680–688** (manual draining of `keyboard_queue` in test code).
  - **Replace with Authentic Assertions**:
    1. Step CPU instructions until `dbg.life_support.as_ref().unwrap().cold_load.has_prompt("FEP> ")` is true.
    2. Inject command `"Show Status"` using `send_command`.
    3. Step CPU instructions until `dbg.life_support.as_ref().unwrap().cold_load.keyboard_queue.filled(&dbg.bus) == 0`.
    4. Assert that the terminal grid contains both `"FEP> "` and the echoed command output.

### 6.5 `crates/xl1200-emu/tests/m4_system_stress_tests.rs`
- Update `test_m4_authentic_rom_step_past_cycle_116_into_kernel` to verify that execution smoothly proceeds into the coprocessor bootloader and FEP kernel routines rather than asserting the obsolete byte-swapped address `0o0777435721`.

---

## 7. Evidence Chain & Reference Mapping

| Finding | Direct Empirical Evidence | Source File & Location |
|:---|:---|:---|
| 37-cycle infinite loop at `0o777401000` | Reviewer 2 trace: cycles 36, 73, 110, 147 repeat with SP leak | `crates/xl1200-emu/src/cpu.rs:75` |
| `0x00f8d13b` unswapped execution | Cycle 13 `Jump FP[0x36]` to `0o0000000000` verified via snapshot | `.agents/.../kernel_reset.json` |
| `Device-PROM` method table layout | `ivory-disasm` symbol dump: `[0x0011] PSCSI-TAPE`, word `0o100` = slot 43 | `docs/reference/macivory/fep/Device-PROM` |
| Authentic `ivBR` injection requirement | MacIvory C bootloader sources (`Ivory.c` lines 1256–1293) | `docs/reference/macivory/substrate/Ivory.c` |
| Test facade in `e2e_fep_tests.rs` | Lines 652–656 write banner; lines 680–688 take words | `crates/xl1200-emu/tests/e2e_fep_tests.rs:648-688` |
| Unreachable pattern warnings | Compiler warning on `10 \| 0o0012` | `crates/xl1200-emu/src/life_support/cold_load.rs:76-78` |
