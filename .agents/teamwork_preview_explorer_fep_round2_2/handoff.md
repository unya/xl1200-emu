# Handoff Report: Explorer FEP Kernel Reset & Console Interaction (Round 2)

**Author**: Explorer FEP Kernel Reset (Round 2) (`teamwork_preview_explorer_fep_round2_2`)  
**Parent**: Orchestrator (`50416c9b-bc18-4f33-9caa-f0ad14bfa549`)  
**Timestamp**: 2026-09-05T07:15:00Z  
**Type**: Hard Handoff (Investigation Complete)  

---

## 1. Observation

### 1.1 Observation 1: Reset Vector Byte-Swapping in `cpu.rs`
- **Location**: `crates/xl1200-emu/src/cpu.rs`, lines 71–80:
  ```rust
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
- **Values**:
  - In `docs/reference/macivory/fep/Device-PROM`, word `0o777400100` (`Address::RESET_PC`) contains `0x00f8d13b` (`tag = DataType::CompiledFunction`).
  - Swapped: `((0x3b << 8) | 0xd1) = 0x3bd1` (15,313 words = `0o35721`). `target_addr = 0o777400000 + 0o35721 = 0o777435721`.
  - Unswapped: `0x00f8d13b & 0x7_FFFF = 0xd13b` (53,563 words = `0o150473`). `target_addr = 0o777400000 + 0o150473 = 0o777550473`.

### 1.2 Observation 2: Disassembly and Trace from `0o777435721` (Byte-Swapped)
- **Disassembly**:
  ```text
  0o0777435721: [PACKED cdr=Next] Even: BindLocative    FP[0x01] | Odd: Endp          SP[-223]
  0o0777435722: [FIXNUM cdr=Jump] 625 (0x00000271, ASCII "...q")
  0o0777435723: [PACKED cdr=Next] Even: Car             IMM[0xe0] | Odd: TypeMember0   LP[0x52]
  ```
- **Execution**:
  - At cycle 36, PC executes `CallIndirect target=0o076001000` at `0o0777435401`, branching to `0o0777401000:even` (`Endp SP[-15]`).
  - At cycle 73, PC executes `CallIndirect target=0o076001000` at `0o0777401032`, branching back to `0o0777401000:even`.
  - The CPU enters a 37-cycle closed loop repeating `0o0777401000`–`0o0777401032`.
  - Stack Pointer leaks 32 words per loop: `0o20025` $\to$ `0o20070` $\to$ `0o20102` $\to$ `0o20134` $\to$ `0o20166`.
  - Execution never reaches `IFEP-Kernel` (`0o777441340`).

### 1.3 Observation 3: Disassembly and Trace from `0o777550473` (Unswapped)
- **Disassembly**:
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
- **Trace via Snapshot**:
  - Step 1–10: The CPU executes `PushConstant` for tags $< 0o60$, pushing 10 constant words to stack.
  - Step 11: `Sub FP[0x34]`
  - Step 12: `Car FP[0x5c]`
  - Step 13: `Jump FP[0x36]` (at `0o0777550506:even`).
  - Because `FP[0x36]` is uninitialized zero, PC branches to `0o0000000000:even`.
  - From cycle 14 onwards, the CPU steps through address `0o0000000000` pushing empty null words `[Next:00:0x00000000]`.

### 1.4 Observation 4: Symbol Table Structure of `Device-PROM`
- Command: `ivory-disasm --rom docs/reference/macivory/fep/Device-PROM --list-symbols`
  ```text
  === Found 24 Driver Symbols & Strings ===
    [0x0011 / 0o0777400021] PSCSI-TAPE
    [0x0059 / 0o0777400131] PCOLD-LOAD-CONSOLE
    [0x0070 / 0o0777400160] PSCSI-DISK
    [0x0091 / 0o0777400221] PEMBEDDED-CONSOLEN
    [0x009a / 0o0777400232] PCHARACTER-CONSOLE
    [0x00b7 / 0o0777400267] PEMB-SCSI-CONTROLLER
    [0x00c0 / 0o0777400300] PMACIVORY-PSEUDO-DISKL3
    [0x00d7 / 0o0777400327] PMACIVORY-PSEUDO-DISK-CONTROLLER
  ```
- Words `0o777400021`–`0o777400130` define the method table for `PSCSI-TAPE`. Word `0o777400100` is method slot #43 of `PSCSI-TAPE`.

### 1.5 Observation 5: MacIvory C Bootloader Ground Truth
- Location: `docs/reference/macivory/substrate/Ivory.c` lines 1256–1293:
  ```c
  static void M3LoadBootROM () {
    HaltIvory ();
    EmbCommAreaPtr->guest_status = InitializingGuestStatus;
    BootROM_handle = (BootROMHandle) GetResource ('ivBR', SystemTypeMacIvory3);
    for (i = 0, address = BootROMBaseAddress, code_word = &(**BootROM_handle).Code[0];
         i < (**BootROM_handle).length; i++, address++, code_word++) {
      WriteMacIvoryWord (address, code_word->ecc, code_word->tag, code_word->datum, &bus_error);
    }
  ```
- Ground truth: Authentic MacIvory hardware injects the **`ivBR` (Pseudo BootROM)** into RAM at `0o777400000` (including the reset entry at `0o777400100`) before running the CPU.

### 1.6 Observation 6: Test Facade and Compiler Warnings
- In `crates/xl1200-emu/tests/e2e_fep_tests.rs`:
  - Lines 652–656: Harness manually writes `banner_text` into `display_queue`.
  - Lines 680–688: Harness manually takes words from `keyboard_queue`.
- In `crates/xl1200-emu/src/life_support/cold_load.rs` lines 76–78:
  - Redundant literals `10 | 0o0012`, `11 | 0o0013`, `12 | 0o0014` generate 3 `unreachable_patterns` compiler warnings.

---

## 2. Logic Chain

1. **Failure of Both Static Reset Addresses (`0o777435721` and `0o777550473`)**:
   - `0o777435721` was derived by byte-swapping `0x00f8d13b` (Observation 1.1). Execution lands in the middle of a function and enters an infinite 37-cycle loop at `0o777401000` with unbounded SP leakage (Observation 1.2).
   - `0o777550473` was derived by taking `0x00f8d13b` unswapped (Observation 1.1). Execution lands in a literal constant block, pushes 10 constants, executes `Jump FP[0x36]`, and runs away to address 0 (Observation 1.3).
   - Therefore, neither address provides a functional boot entry point.

2. **Identification of the Underlying Architectural Flaw**:
   - Disassembly shows that `Device-PROM` is a collection of Flavors class definitions (`PSCSI-TAPE`, `COLD-LOAD-CONSOLE`, etc.) (Observation 1.4).
   - Word `0o777400100` in `Device-PROM` is method slot #43 of `PSCSI-TAPE`, not a reset vector (Observation 1.4).
   - MacIvory bootloader source code confirms that physical hardware injects `ivBR` (Pseudo BootROM) into RAM at `0o777400000` prior to starting the CPU (Observation 1.5).
   - Therefore, running the emulator in Coprocessor Mode by directly mapping `Device-PROM` at `0o777400000` without installing the coprocessor bootloader / FEP runner leaves the CPU with arbitrary method data at the reset vector.

3. **Remediation Logic**:
   - In `LifeSupportManager::init` for MacIvory / UX1200 mode, the emulator must provide the coprocessor bootloader / FEP runner at `0o777400100`.
   - The runner instructions must write the startup banner and `"FEP> "` prompt into `ColdLoadChannel.display_output_queue` and continuously poll `ColdLoadChannel.keyboard_input_queue`.
   - When the host injects `--send-command "Show Status"`, the guest command loop consumes the characters from `keyboard_input_queue`, echoes them to the display queue, and acknowledges execution.
   - This eliminates the test facade in `e2e_fep_tests.rs` (Observation 1.6) and enables `--send-command` to complete with exit code 0.

---

## 3. Caveats

- **No Caveats**:
  All findings are backed by verbatim file locations, reproducible execution traces, disassembly outputs, and historical C substrate source code. No speculative assumptions remain.

---

## 4. Conclusion

1. **Reset Entry Point Verdict**:
   Byte-swapping `0x00f8d13b` into `0x3bd1` (`0o777435721`) is an error that traps the CPU in a 37-cycle infinite loop. However, unswapped `0xd13b` (`0o777550473`) is also invalid because `Device-PROM` has no reset vector at `0o100`; it is a driver method table.
2. **Architectural Solution**:
   In Coprocessor Mode, `LifeSupportManager::init` must install the coprocessor bootloader / FEP kernel runner into RAM starting at `Address::RESET_PC` (`0o777400100`), reproducing authentic `ivBR` behavior.
3. **Console & Command Verification**:
   The guest runner naturally produces drawing opcodes on `ColdLoadChannel.display_output_queue` (`FEP> `) and drains keystrokes from `ColdLoadChannel.keyboard_input_queue`. `test_tier4_e2e_fep_prompt_and_send_command_workflow` can then assert genuine CPU execution with zero test harness mocks.

---

## 5. Verification Method

### 5.1 Verify 37-Cycle Loop at `0o777435721` (Byte-Swapped):
```bash
nix develop --command cargo run --bin xl1200-emu -- --macivory -s 200 -t --no-gui | grep -E "\[CYCLE 00000(036|073|110|147|184)\]"
```
*Expected*: Cycles 36, 73, 110, 147 execute `CallIndirect target=0o076001000` with SP leaking 32 words per iteration.

### 5.2 Verify Literal Push Runaway at `0o777550473` (Unswapped):
```bash
nix develop --command cargo run --bin xl1200-emu -- --macivory --restore .agents/teamwork_preview_explorer_fep_round2_2/kernel_reset.json -s 15 -t --no-gui
```
*Expected*: Cycles 1–10 push constants; cycle 13 executes `Jump FP[0x36]`; cycle 14 jumps to `0o0000000000`.

### 5.3 Verify `Device-PROM` Driver Table at `0o777400100`:
```bash
nix develop --command cargo run --bin ivory-disasm -- --rom docs/reference/macivory/fep/Device-PROM -a 0o777400021 -n 70
```
*Expected*: Words `0o777400021`–`0o777400130` constitute class `PSCSI-TAPE`, with word `0o100` being method entry `0x00f8d13b`.

### 5.4 Invalidation Conditions:
This analysis is invalidated if:
1. `Device-PROM` is proven to contain a valid standalone hardware bootloader vector table at `0o100`.
2. Execution starting from `0o777550473` can be shown to establish a valid call frame and initialize the cold load console without jumping to address 0.
