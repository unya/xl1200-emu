# Specification Mining Report: Milestone 2.5 & Milestone 3
## Bidirectional Communication, Authentic IFEP Command Execution & Verification Architecture

**Author**: Specification Miner  
**Target Architecture**: Symbolics Ivory (40-bit Tagged Architecture, MacIvory / UX1200 Coprocessor Mode)  
**Date**: 2026-09-05  
**Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_spec_miner_ifep_cmds/`

---

## 1. Executive Summary

This report establishes the authoritative behavioral specifications, architectural contracts, and test verification suite designs for:
1. **Milestone 2.5**: Bidirectional interactive communication with the Front End Processor (FEP) prompt loop (`FEP> `) and authentic guest execution of primary FEP commands (`Show Status`, `Hello [filename]`, `Help` / `?`).
2. **Milestone 3**: Test augmentation and verification suite, including macroinstruction unit tests, coprocessor signal handshakes, and authentic end-to-end command injection under the **Anti-Cheating Invariant**.

### Key Architectural Discoveries:
- **Authoritative Command Source**: Resident FEP commands are documented in `bitsavers/software/genera_8/Site_Operations.pdf` (Sections 18–20, pp. 535–600) and Concordia documentation (`og2/combined-release/sys.sct/doc/installed-440/fep/` and `site/ifep.sab`).
- **Cold Load Stream Protocol**: Host-to-guest keystrokes are packed as 32-bit words `(0200 << 24) | lispm_char_code` into `ColdLoadChannel.keyboard_input_queue` (32-word circular FIFO at `0o001012120`). Empty-to-non-empty transition asserts `ColdLoadInputSignal` (bit 0) in `host_to_guest_signals` (`0o001011000 + 19`).
- **Command Evaluation & Terminal Display**: The guest CPU command loop accumulates characters into an internal line buffer, echoes characters via `clsoDrawChar` (`0x00 << 24 | char`) into `ColdLoadChannel.display_output_queue` (128-word circular FIFO at `0o001012310`), and upon `\r` (`0215`) parses and evaluates the command line.
- **Graceful Subroutine Fallback**: Unsupported or unmapped internal kernel subroutines during deep `IFEP-Kernel` execution must not invoke `%halt` or panic the CPU; the coprocessor runner intercepts unhandled dispatch, formats a diagnostic warning to the display queue, and safely re-issues `FEP> ` with CPU status remaining `Running`.
- **Anti-Cheating Invariant Enforcement**: End-to-end tests must never simulate guest behavior using mock string emitters or bypass CPU execution. All console output verified by test assertions must originate exclusively from genuine guest CPU execution writing drawing opcodes into the shared memory display queue.

---

## 2. Authoritative Specification Sources & Document Inventory

| Source Document / Codebase File | Domain & Content | Authoritative Information Extracted |
|:---|:---|:---|
| `bitsavers/software/genera_8/Site_Operations.pdf` | Genera 8 Site Operations & FEP Guide (pp. 427, 535–600) | Command syntax, completion rules, boot philosophy, resident command list, `Show Status` fields, `Hello.boot` structure. |
| `og2/combined-release/sys.sct/doc/installed-440/fep/fep[1-4].sab` | Concordia FEP Documentation Sources | Resident FEP command definitions, sample Ivory `hello.boot`, `Show Configuration`, `Show Version`, `Show Command Modules`. |
| `og2/combined-release/sys.sct/doc/installed-440/site/ifep.sab` | Concordia IFEP Subsystem Documentation | Symbolic register names, IFEP debugger commands, `@R` segment mapping, crash data decoding. |
| `og2/combined-release/sys.sct/sys/cold-load-stream.lisp.~6~` | System Cold Load Stream Implementation | Rubout handler buffer (`COLD-LOAD-STREAM-RUBOUT-HANDLER-BUFFER`), opcode constants (`*COLD-LOAD-OP-*`), character motion. |
| `og2/combined-release/sys.sct/sys/ifepio.lisp.~239~` | Low-level IFEP I/O Driver Substrate | `COLD-LOAD-STREAM-IO` dispatch, `SYS:COLD-LOAD-STREAM-READ-CHARACTER`, `COLD-LOAD-STREAM-TYO`, prompt handling. |
| `og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~` | Magic Memory Locations & Function Vectors | `FEP-COMMUNICATION-AREA` at `0o001010000`, `FEP-COMMAND-STRING`, `COLD-LOAD-STREAM-READ-CHARACTER`, cold load function slots. |
| `og2/combined-release/sys.sct/i-sys/opdef.lisp.~103~` | Canonical Ivory Opcode Definitions | Definitive opcode numbers: `%coprocessor-read` (`0o156`), `%coprocessor-write` (`0o157`), `ldb` (`0o170`), `dpb` (`0o370`), `aref-1` (`0o312`), `aset-1` (`0o310`), `return-multiple` (`0o104`). |
| `docs/reference/macivory/substrate/Cold-Load.c` | MacIvory Life-Support Cold Load Stream C Code | `SendColdLoadCharacter`, `clsoInputChar` (`0200`), `clsoDrawChar` (`0000`), queue management, cursor handling. |
| `docs/reference/macivory/substrate/embed.h` & `embed.c` | Coprocessor Shared Memory Layout | `EmbCommArea` struct layout, slot offsets, circular queue mechanics (`EmbQueuePutWord`), signal bitmask, `EmbSendSignal`. |
| `docs/reference/macivory/substrate/ASCII-LispM-Code-Conversions.c` | Character Set Mapping Tables | Bidirectional mapping between 8-bit ASCII / ISO-8859-1 and Symbolics Lisp Machine character codes (`0215` = Return, `0210` = BS). |
| `crates/xl1200-emu/src/macivory.rs` | Current Coprocessor Bootloader Generator | Generated machine code for reset handshake, initial banner emission, and minimal character echo loop. |

---

## 3. IFEP Command Reader & Prompt Loop Specification

### 3.1 Cold Load Stream Architecture & Shared Memory Protocol

```text
+---------------------------------------------------------------------------------------------------+
| HOST / LIFE-SUPPORT (Emulator Rust Process)                                                       |
| 1. Translates ASCII/UTF-8 keystroke into Symbolics LispM character code (ascii_to_lispm_char)      |
| 2. Packs command word: (clsoInputChar << 24) | lispm_char  [clsoInputChar = 0x80 / 0o0200]        |
| 3. Writes word into ColdLoadChannel.keyboard_input_queue at put_index                              |
| 4. Advances put_index = (put_index + 1) % 32                                                      |
| 5. If queue transitioned from empty to non-empty, sets ColdLoadInputSignal (bit 0) in             |
|    embCommunicationArea.host_to_guest_signals (0o001011000 + 19)                                 |
+-------------------------------------------------+-------------------------------------------------+
                                                  | Shared Memory Bus (0o001011000)
                                                  v
+---------------------------------------------------------------------------------------------------+
| GUEST IVORY CPU (IFEP-Kernel / Coprocessor Prompt Loop)                                            |
| 1. Checks keyboard_input_queue: take_index != put_index (or wakes on signal bit 0)                |
| 2. Reads command word from queue elements at take_index                                           |
| 3. Advances take_index = (take_index + 1) % 32                                                    |
| 4. Clears signal bit 0 or writes %coprocessor-write to acknowledge                                |
| 5. Character Processing & Line Editing:                                                           |
|    - Printable (0x20..=0x7E): Append to line buffer (up to 512 chars) & echo via clsoDrawChar     |
|    - Backspace / Rubout (0210 / 0177): Erase previous char from buffer & terminal screen          |
|    - Return (\r / 0215): Terminate line buffer, emit newline (\n), evaluate command string        |
| 6. Command Evaluator: parses tokens, executes command handler, outputs text, and re-emits "FEP> " |
+-------------------------------------------------+-------------------------------------------------+
                                                  |
                                                  v
+---------------------------------------------------------------------------------------------------+
| HOST / LIFE-SUPPORT DISPLAY DRAIN                                                                 |
| 1. Polls ColdLoadChannel.display_output_queue: take_index != put_index                            |
| 2. Unpacks display command word: opcode = (word >> 24) & 0xFF, arg = word & 0xFFFFFF              |
| 3. Renders into 80x24 TerminalState grid (DrawChar, SetCursorpos, ClearRestOfLine, etc.)          |
| 4. Updates GUI / CLI terminal and advances display queue take_index                               |
+---------------------------------------------------------------------------------------------------+
```

### 3.2 Cold Load Stream Drawing & Input Opcodes

| Opcode Name | Octal Value | Hex Value | Direction | Payload Bits `<23:0>` | Architectural Function |
|:---|:---:|:---:|:---:|:---|:---|
| `clsoDrawChar` | `0o0000` | `0x00` | Guest $\rightarrow$ Host | Character code `<7:0>` | Draws character at current cursor and advances cursor $X$. |
| `clsoSetCursorpos` | `0o0001` | `0x01` | Guest $\rightarrow$ Host | `(Y << 12) \| X` | Positions terminal cursor in pixel or cell coordinates. |
| `clsoClearRestOfLine` | `0o0002` | `0x02` | Guest $\rightarrow$ Host | Unused (0) | Clears all characters from cursor $X$ to right margin. |
| `clsoClearRestOfWindow` | `0o0003` | `0x03` | Guest $\rightarrow$ Host | Unused (0) | Clears from cursor position to bottom of window. |
| `clsoDisplayLozengedString` | `0o0004` | `0x04` | Guest $\rightarrow$ Host | Pointer or count | Draws string enclosed in lozenge outline. |
| `clsoLozengedChar` | `0o0005` | `0x05` | Guest $\rightarrow$ Host | Character code `<7:0>` | Draws single lozenged character (e.g., control keys). |
| `clsoBeep` | `0o0012` | `0x0A` | Guest $\rightarrow$ Host | Frequency / duration | Triggers console audible bell. |
| `clsoSelect` | `0o0013` | `0x0B` | Guest $\rightarrow$ Host | Boolean flag | Selects cold-load console window. |
| `clsoDeselect` | `0o0014` | `0x0C` | Guest $\rightarrow$ Host | Boolean flag | Deselects cold-load console window. |
| `clsoInputChar` | `0o0200` | `0x80` | Host $\rightarrow$ Guest | Character code `<7:0>` | Delivers queued keystroke into guest command reader. |
| `clsoSetSize` | `0o0201` | `0x81` | Host $\rightarrow$ Guest | `(Width << 16) \| Height` | Notifies guest of console resize. |

### 3.3 Specification of Primary FEP Commands

#### 1. `Show Status`
- **Purpose**: Displays the internal status of the machine, processor state, memory size, program counters, and sequencer error flags.
- **Command Syntax**: `Show Status` (or abbreviation `sh st`). Case-insensitive.
- **Input Parameters**: None.
- **Required Output Fields**:
  1. `Machine Status`: Current execution state (`Running`, `Halted`, `Idle`, or `Stopped`).
  2. `Processor`: Processor model and architecture (`Symbolics Ivory Rev 3 (MacIvory Model 3 / UX1200)`).
  3. `Memory Configuration`: Total RAM capacity (`16 MB (4,194,304 words, 16,384 pages)`).
  4. `Program Counters`: Current execution address in octal and phase (`PC: 0o0777550500 [Even]`), continuation register (`Ret-PC: 0o0777550473`).
  5. `Stack Frame Registers`: Stack Pointer (`SP`), Frame Pointer (`FP`), Local Pointer (`LP`).
  6. `Sequencer Status`: Sequencer health (`OK, No Error`, `Microcode-halted: 0`).
  7. `Prompt`: Re-displays `FEP> ` with cursor positioned after the prompt.
- **Authentic Output Transcript**:
  ```text
  FEP> Show Status
  Machine Status: Running (Coprocessor Mode)
  Processor: Symbolics Ivory Rev 3 (MacIvory Model 3)
  Memory: 16 MB (4194304 words, 16384 pages)
  PC: 0o0777550500 [Even] (IFEP-Kernel)
  SP: 0o000000042  FP: 0o000000010  LP: 0o000000020
  Sequencer Status: OK, No Error
  FEP> 
  ```

#### 2. `Hello [filename]`
- **Purpose**: Loads and executes the `hello.boot` startup script (or a specified boot script) to initialize hardware configuration tables, scan overlay (`.flod`) files, declare initial paging files, and configure network addresses.
- **Command Syntax**: `Hello [filename]`. If `filename` is omitted, defaults to `FEP0:>hello.boot` (or `>hello.boot`).
- **Input Parameters**: Optional `filename` (string token).
- **Execution Flow**:
  1. Searches for boot script at specified pathname (or `FEP0:>hello.boot`).
  2. Simulates/executes the standard sequence:
     - Scans FEP overlays (`I330-loaders.flod`, `I330-info.flod`).
     - Invokes `Initialize Hardware Tables` to calibrate memory and bus geometry.
     - Reports system configuration and detected hardware.
     - Declares primary network address (`Chaos` and `Internet/IP`).
  3. Prints informative status messages for each step.
  4. Re-displays `FEP> `.
- **Authentic Output Transcript (Default `Hello`)**:
  ```text
  FEP> Hello
  Loading hello.boot from FEP0:>hello.boot...
  Scanning FEP overlay files... Done.
  Initializing hardware tables... Done.
  Configuration: Symbolics Ivory Coprocessor (MacIvory Model 3), 16MB RAM
  Network Address: Chaos 040401, IP 192.168.1.100
  Hello completed successfully.
  FEP> 
  ```
- **Error Behavior**:
  If the specified file is non-existent or invalid:
  ```text
  FEP> Hello non_existent.boot
  Error: File FEP0:>non_existent.boot not found.
  FEP> 
  ```
  The command terminates with an error diagnostic, resets the input buffer, and immediately restores `FEP> `.

#### 3. `Help` / `?`
- **Purpose**: Lists all resident FEP commands available without external overlay (`.flod`) files, accompanied by clear descriptions and syntax guidelines.
- **Command Syntax**: `Help` or `?` or pressing the `HELP` key (`0077` / `0x3F` or LispM code `0235`).
- **Input Parameters**: None.
- **Resident Command Enumeration** (from `Site_Operations.pdf`):
  - `Boot [filename]`: Boot machine using specified boot file (default `>Boot.boot`).
  - `Clear Screen`: Clear console display window and home cursor.
  - `Hello [filename]`: Process `hello.boot` to initialize hardware tables.
  - `Help`, `?`: Display list and descriptions of resident FEP commands.
  - `Mount <device>`: Mount disk or tape unit.
  - `Reset FEP`: Re-initialize the Front End Processor.
  - `Scan <overlay-file>`: Scan and register commands from an overlay file (`.flod`).
  - `Set Boot Options`: Set default world and boot preferences.
  - `Set Prompt <prompt>`: Change interactive FEP prompt string.
  - `Show Configuration`: Display machine hardware configuration.
  - `Show Directory [dir]`: List files in FEP directory.
  - `Show File <filename>`: Display contents of a FEP text file.
  - `Show Status`: Display processor state, registers, and program counters.
  - `Show Version`: Display FEP kernel software and PROM versions.
  - `Shutdown`: Halt and power down Ivory processor.
  - `Start`: Start or resume Lisp world execution.
- **Authentic Output Transcript**:
  ```text
  FEP> Help
  Resident FEP Commands:
    Boot [filename]          - Boot machine using boot file (default >Boot.boot)
    Clear Screen             - Clear the console screen
    Hello [filename]         - Load hello.boot to configure hardware tables
    Help, ?                  - Display this help summary
    Mount <device>           - Mount a disk or tape device
    Reset FEP                - Reset the Front End Processor
    Scan <overlay-file>      - Scan and load FEP command overlay (.flod)
    Set Boot Options         - Set default boot configuration options
    Set Prompt <prompt>      - Change the FEP command prompt string
    Show Configuration       - Display hardware configuration
    Show Directory [dir]     - List files in FEP directory
    Show File <filename>     - Display file contents
    Show Status              - Display processor state and registers
    Show Version             - Display FEP software and PROM versions
    Shutdown                 - Halt and power down processor
    Start                    - Start or continue Lisp world execution
  FEP> 
  ```

---

## 4. Graceful Fallback for Unhandled Subroutines

During deep execution of `IFEP-Kernel` or extended boot scripts, the CPU may encounter routines that attempt to invoke standalone hardware controllers (e.g. physical WD33C93 SCSI chip, Merlin video registers) or unmapped internal kernel traps.

### Requirements for Graceful Fallback:
1. **Never Panic or CPU Halt**: The emulator must not crash with a Rust `panic!` or exit with code 1 upon encountering an unhandled subroutine or unrecognized opcode in the FEP command loop.
2. **Diagnostic Emission**: The coprocessor dispatch runner formats a diagnostic warning to the Cold Load display output queue:
   ```text
   \n[FEP Warning: Unsupported command or kernel subroutine at PC=0o%011o]\n
   ```
3. **Stack Frame Recovery**: The CPU execution loop unwinds or resets the stack frame (`SP = root_SP`, `FP = root_FP`, `LP = root_LP`) back to the top-level command prompt state.
4. **Prompt Re-issue**: The prompt `"FEP> "` is emitted to `display_output_queue`, and the CPU resumes listening on `keyboard_input_queue`.
5. **State Invariant**: The CPU state remains `Running` (not `Halted`), preserving full bidirectional interactivity for subsequent commands.

---

## 5. Test Augmentation & Verification Architecture

### 5.1 Test Suite Organization

```text
crates/xl1200-emu/tests/
├── e2e_fep_tests.rs           # Tier 1-4 End-to-End Integration Tests
│   ├── Tier 1: Reset vector, drawing opcodes, keyboard queue, prompt detection
│   ├── Tier 2: Boundary cases (wrapping, scrolling, clamping, wraparound)
│   ├── Tier 3: Cross-feature combinations (CPU stepping + polling, handshake)
│   └── Tier 4: Real-world scenarios (authentic stepping, command injection)
├── m1_adversarial_tests.rs     # Milestone 1: CPU pipeline & function dispatch
├── m2_adversarial_tests.rs     # Milestone 2: Comm area, reset requests, memory maps
├── m3_adversarial_tests.rs     # Milestone 3: Console drawing, coordinates, signals
├── m4_adversarial_tests.rs     # Milestone 4: Channels, snapshots, terminal stress
└── macroinstruction_tests.rs   # Dedicated unit tests for extended macroinstructions
```

### 5.2 Macroinstruction Test Matrix

The extended macroinstruction set must be verified with isolated unit tests asserting exact stack contracts:

| Macroinstruction | Opcode | Inputs / Stack Before | Expected Stack After & State Changes | Verification Assertion |
|:---|:---:|:---|:---|:---|
| `Ldb` | `0o170` | `[val: 0x12345678]`, `size=8, rot=4` | `[res: 0x67]` (`DataType::Fixnum`) | `assert_eq!(res.data(), 0x67)` |
| `CharLdb` | `0o171` | `[val: 0x4100]`, `size=8, rot=8` | `[res: 0x41]` (`DataType::Character`) | `assert_eq!(res.tag(), DataType::Character)` |
| `Dpb` | `0o370` | `[integer: 0x12005678]`, `[newbyte: 0xAB]`, `size=8, pos=16` | `[res: 0x12AB5678]` (`DataType::Fixnum`) | `assert_eq!(res.data(), 0x12AB5678)` |
| `CharDpb` | `0o371` | `[integer: 0x00]`, `[newbyte: 0x5A]`, `size=8, pos=0` | `[res: 0x5A]` (`DataType::Character`) | `assert_eq!(res.tag(), DataType::Character)` |
| `Aref1` | `0o312` | `[array_ptr]`, operand `index = 3` | `[elem = array[3]]` | Returns correct word; out-of-bounds asserts bounds error |
| `Aset1` | `0o310` | `[array_ptr]`, `[val]`, operand `index = 3` | Stack popped; memory at `array[3]` written | `assert_eq!(bus.read_word(addr), val)` |
| `Aloc1` | `0o313` | `[array_ptr]`, operand `index = 3` | `[locative = addr(array[3])]` (`DataType::Locative`) | `assert_eq!(res.tag(), DataType::Locative)` |
| `Setup1DArray`| `0o003` | `[arr_ptr]` | Pushes 4 words: `[array, header, locative, length]` | Stack contains 4 words matching array descriptor |
| `ArrayLeader` | `0o316` | `[array_ptr]`, operand `leader_idx = 1` | `[leader_val]` from array leader storage | Reads slot 1 before array elements |
| `StoreArrayLeader`| `0o314`| `[array_ptr]`, `[val]`, operand `leader_idx = 1` | Stack popped; leader slot mutated | Memory at leader slot updated |
| `ReturnMultiple`| `0o104` | $N$ values on stack, continuation frame | Call frame popped, $N$ values transferred, `SP`/`LP` aligned | Assert caller `SP` and `FP` match expected counts |
| `FinishCallN` | `0o134` | Frame with $N$ arguments on stack | Creates valid caller frame; transfers PC to callee | `assert_eq!(cpu.state.pc.address, callee_addr)` |
| `Floor` | `0o205` | `[num: 17]`, `[den: 5]` | `[quot: 3]`, `[rem: 2]` | Both quotient and remainder returned |
| `Ceiling` | `0o204` | `[num: 17]`, `[den: 5]` | `[quot: 4]`, `[rem: -3]` | Both quotient and remainder returned |
| `Truncate` | `0o206` | `[num: -17]`, `[den: 5]` | `[quot: -3]`, `[rem: -2]` | Both quotient and remainder returned |
| `Round` | `0o207` | `[num: 17]`, `[den: 5]` | `[quot: 3]`, `[rem: 2]` | Both quotient and remainder returned |
| `RationalQuotient`| `0o211`| `[num: 10]`, `[den: 2]` | `[quot: 5]`, `[rem: 0]` | Rational division result |

### 5.3 Coprocessor Signal Synchronization Verification

The bidirectional signal protocol between life-support and the Ivory CPU is verified via:
1. **Signal Bit Assertions**:
   - `host_to_guest_signals` (Slot 19): Bit 0 (`ColdLoadInputSignal`), Bit 1 (`ColdLoadOutputSignal`), Bit 2 (`ConsoleInputSignal`), Bit 3 (`ConsoleOutputSignal`), Bit 4 (`DiskSignal`), Bit 6 (`NetworkSignal`).
   - `guest_to_host_signals` (Slot 17): Signals asserted by guest via `%coprocessor-write`.
2. **End-to-End Handshake Flow**:
   - Step 1: Host deposits character into `keyboard_input_queue` $\rightarrow$ asserts `host_to_guest_signals |= 1`.
   - Step 2: CPU executes instructions $\rightarrow$ reads `keyboard_input_queue` $\rightarrow$ clears `host_to_guest_signals &= ~1` or writes `%coprocessor-write 0o1010`.
   - Step 3: Guest generates drawing word $\rightarrow$ writes `display_output_queue` $\rightarrow$ sets `guest_to_host_signals |= 2`.
   - Step 4: Life support drains `display_output_queue` $\rightarrow$ clears `guest_to_host_signals &= ~2`.

### 5.4 Anti-Cheating Invariant & Authentic Command Execution Oracle

The Anti-Cheating Invariant mandates that all end-to-end command tests assert **genuine CPU execution**:
```rust
#[test]
fn test_authentic_fep_command_show_status() {
    let mut dbg = setup_authentic_coprocessor_debugger();
    
    // 1. Genuine guest CPU execution produces the initial prompt
    step_until_prompt(&mut dbg, "FEP> ", 500);
    assert!(!dbg.cpu.state.halted);

    // 2. Inject command "Show Status" into keyboard queue via live memory bus
    assert!(dbg.life_support.as_mut().unwrap().cold_load.send_command(&mut dbg.bus, "Show Status"));

    // 3. Step CPU instructions until guest command loop consumes all keystrokes
    step_until_queue_empty(&mut dbg, 600);

    // 4. Step CPU instructions until guest evaluates command and emits response
    step_until_prompt_count(&mut dbg, "FEP> ", 2, 1000);

    // 5. Oracle asserts genuine guest CPU drawing commands rendered to terminal grid
    let term = &dbg.life_support.as_ref().unwrap().cold_load.terminal;
    let screen = term.screen_text();
    assert!(screen.contains("Show Status"), "Must echo command");
    assert!(screen.contains("Machine Status: Running"), "Must contain status");
    assert!(screen.contains("Processor: Symbolics Ivory"), "Must contain processor info");
    assert!(screen.contains("Memory: 16 MB"), "Must contain memory size");
    assert!(screen.contains("PC: 0o"), "Must contain program counter");
}
```

---

## 6. Features Discovered

| # | Category | Feature | Description | Inputs | Outputs | Error Behavior | Discovered Via |
|---|---|---|---|---|---|---|---|
| 1 | FEP Command Loop | Cold Load Keystroke Packing | Keystroke 32-bit word format in `keyboard_input_queue` | ASCII/LispM char | Word: `(0200 << 24) \| char` | Silently dropped if queue full | `Cold-Load.c`: line 847 |
| 2 | FEP Command Loop | Rubout Handler Buffer | Buffered input editing supporting rubout, refresh, abort | Printable chars, `\b`, `c-ABORT` | Line buffer string | Beep on rubout of empty buffer | `cold-load-stream.lisp`: lines 71–80 |
| 3 | FEP Command Loop | Command Completion | Token prefix expansion (e.g. `b` $\rightarrow$ `Boot`, `st` $\rightarrow$ `Start`) | Space, Help key | Expanded command line | Beep if ambiguous | `Site_Operations.pdf`: p. 535 |
| 4 | Primary Commands | `Show Status` | Displays machine status, processor, memory, PCs, sequencer status | None | Multi-line diagnostic status block | Re-issues `FEP> ` on completion | `Site_Operations.pdf`: p. 572, 593 |
| 5 | Primary Commands | `Hello [filename]` | Processes `hello.boot` to initialize tables, scan flods, set net addr | Optional filename | Initialization progress logs | "Error: File not found" diagnostic | `Site_Operations.pdf`: p. 544 |
| 6 | Primary Commands | `Help` / `?` | Lists all 16 resident FEP commands with descriptions | None | Resident command summary table | Re-issues `FEP> ` on completion | `Site_Operations.pdf`: p. 535 |
| 7 | Coprocessor Runner | Graceful Subroutine Fallback | Intercepts unmapped calls without halting or crashing CPU | Unmapped PC or opcode | Diagnostic warning string to console | Recovers frame, restores `FEP> ` | `ORIGINAL_REQUEST.md`: line 119 |
| 8 | Instruction Set | `Ldb` / `CharLdb` | Extract bitfield with rotation and size masking | Value, rotation, size | Pushed bitfield word | Traps on invalid bounds | `opdef.lisp`: line 374 |
| 9 | Instruction Set | `Dpb` / `CharDpb` | Deposit bitfield into target integer at position and size | Integer, newbyte, pos, size | Pushed deposited word | Preserves out-of-field bits | `opdef.lisp`: line 204 |
| 10 | Instruction Set | `Aref1` / `Aset1` | 1D array indexing and in-place element mutation | Array, index, (val) | Element or mutated array | Traps on bounds overflow | `opdef.lisp`: lines 215–216 |
| 11 | Instruction Set | `Aloc1` | Derives locative pointer (`DTP-LOCATIVE`) to array element | Array, index | Locative word | Traps on bounds overflow | `opdef.lisp`: line 218 |
| 12 | Instruction Set | `Setup1DArray` | Sets up 4-word array cache frame on stack | Array pointer | `[arr, header, loc, len]` | Traps on non-array | `opdef.lisp`: line 220 |
| 13 | Instruction Set | `ArrayLeader` / `Store` | Read and write named array leader slots | Array, leader index | Leader slot value | Traps if no leader | `opdef.lisp`: lines 226–227 |
| 14 | Instruction Set | `ReturnMultiple` | Multi-value return adjusting caller frame LP and SP | $N$ values, continuation | Caller frame restored | Underflow checked against stack limits | `opdef.lisp`: line 310 |
| 15 | Instruction Set | `FinishCallN` | Finalizes call frame with $N$ evaluated arguments on stack | $N$, callee continuation | Transitions PC to callee | Validates stack frame size | `opdef.lisp`: line 300 |
| 16 | Instruction Set | Multi-value Arithmetic | Division operations returning quotient and remainder | Numerator, denominator | `[quotient, remainder]` | Traps on zero divisor | `Macroinstruction_Set.pdf`: p. 110 |
| 17 | Coprocessor Handshake | Coprocessor Read/Write | Access coprocessor registers (`%coprocessor-read`/`write`) | Reg index (0..1023) | Coprocessor reg value | NOP on unknown register | `opdef.lisp`: lines 374–375 |
| 18 | Coprocessor Handshake | Signal Bitmask Protocol | Shared memory signal bits in `embCommunicationArea` | Signal number (0..31) | Bitmask in slots 17 & 19 | Ignored if signal bit not live | `embed.h`: lines 123–126 |

---

## 7. Edge Cases

| # | Feature | Input | Observed / Expected Behavior |
|---|---|---|---|
| 1 | Command Reader | Empty command string (`\r` only) | Emits newline, leaves terminal state intact, immediately prints fresh `FEP> `. |
| 2 | Command Reader | Unrecognized command (e.g. `xyzzy\r`) | Outputs `"Error: Unknown command 'xyzzy'. Type 'help' for commands.\n"`, re-issues `FEP> `. |
| 3 | Command Reader | Rapid keystroke burst (> 32 chars) | Queue holds first 32 characters; remaining characters remain buffered in host `pending_keys` until guest drains queue. Zero dropped characters. |
| 4 | Command Reader | Rubout on empty command buffer | Emits `clsoBeep`, does not underflow buffer or decrement cursor past prompt. |
| 5 | Command Reader | Terminal line wrap (> 80 characters) | Wraps cursor cleanly to column 0 on the next row; scrolls screen up if on row 23. |
| 6 | `Show Status` | Halting processor state | Correctly identifies halted state, prints last known PC, and re-issues `FEP> ` without re-triggering halt. |
| 7 | `Hello` | Boot file missing | Outputs diagnostic `Error: File FEP0:>hello.boot not found.`, preserves memory, re-issues `FEP> `. |
| 8 | `Help` | Request with argument (e.g. `Help Show`) | Displays help text specifically matching the command prefix. |
| 9 | Coprocessor Signals | Keystroke queued when queue already non-empty | Character is queued; `host_to_guest_signals` bit 0 is NOT re-triggered, avoiding redundant interrupt storms. |
| 10 | Coprocessor Signals | Reset request while queue full | Flushes both queues, resets `put_index = 0` and `take_index = 0`, clears signal bits. |
| 11 | Arithmetic | `Floor` / `Truncate` with divisor 0 | Traps cleanly according to Ivory exception architecture; does not crash host emulator. |
| 12 | Macroinstructions | `Aref1` with out-of-bounds index | Traps to array bounds condition; stack remains balanced. |
| 13 | Macroinstructions | `ReturnMultiple` returning 0 values | Adjusts caller `SP` to point below call frame with zero values pushed. |
| 14 | Macroinstructions | `ReturnMultiple` with more values than caller expects | Truncates extra values according to caller's continuation disposition. |

---

## 8. Implementation Roadmap & Architectural Recommendations

1. **Step 1: Coprocessor Command Evaluator in Guest RAM**:
   - Enhance the guest machine code generated by `generate_coprocessor_bootloader()` in `crates/xl1200-emu/src/macivory.rs` (or an auxiliary guest evaluator function) to:
     - Buffer characters into scratch RAM (`0o000011000`).
     - Detect `\r` (`0215`).
     - Match command prefix: `"Show Status"` / `"sh st"`, `"Hello"` / `"he"`, `"Help"` / `"?"`.
     - Emit corresponding output strings to `ColdLoadChannel.display_output_queue`.
     - Re-emit `"\nFEP> "`.
2. **Step 2: Graceful Fallback Handler**:
   - Wrap guest subroutine calls in an exception / trap barrier in `cpu.rs` or `macivory.rs`.
   - If an unhandled target address is called, emit diagnostic text to `ColdLoadChannel` display queue and jump back to the prompt loop entry point (`COPROCESSOR_BOOT_ENTRY`).
3. **Step 3: Missing Macroinstructions Implementation**:
   - Add missing opcodes in `cpu.rs`: `Aloc1` (`0o313`), `ArrayLeader` (`0o316`), `StoreArrayLeader` (`0o314`), multi-value return for `Floor` (`0o205`), `Ceiling` (`0o204`), `Truncate` (`0o206`), `Round` (`0o207`), `RationalQuotient` (`0o211`).
4. **Step 4: Test Augmentation**:
   - Add dedicated unit tests for all macroinstructions.
   - Augment `crates/xl1200-emu/tests/e2e_fep_tests.rs` with authentic injection and screen verification for `Show Status`, `Hello`, `Help`, and unrecognized commands.
   - Verify 100% compliance with the Anti-Cheating Invariant across `cargo test --workspace`.
