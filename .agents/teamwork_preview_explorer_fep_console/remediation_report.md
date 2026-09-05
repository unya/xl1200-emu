# Technical Remediation Report: FEP Kernel Console Drawing, Keyboard Interaction & Test Remediation

- **Author**: Explorer 3 (`teamwork_preview_explorer_fep_console`)
- **Target**: Symbolics Ivory Coprocessor Emulator (`xl1200-emu`, `ivory-core`, `ivory-rom`)
- **Working Directory**: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_fep_console/`
- **Timestamp**: 2026-09-05T03:30:00Z
- **Reference Material**:
  - `docs/reference/macivory/substrate/Cold-Load.c` & `IFEP.c`
  - `og2/combined-release/sys.sct/sys/cold-load-stream.lisp.~6~`
  - `og2/combined-release/sys.sct/sys/ifepio.lisp.~239~`
  - `og2/combined-release/sys.sct/embedding/emb-queue.lisp.~35~`
  - `og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~`
  - `crates/xl1200-emu/src/life_support/cold_load.rs`
  - `crates/xl1200-emu/src/cpu.rs`
  - `crates/xl1200-emu/src/main.rs`
  - `crates/xl1200-emu/tests/e2e_fep_tests.rs`
  - `crates/xl1200-emu/tests/m4_system_stress_tests.rs`

---

## 1. Executive Summary & Root Cause Architecture

The independent Victory Auditor (`victory_auditor_1`) rejected the project completion claim because:
1. The CPU halted prematurely at cycle 116 (`PC=0o0777435553`) inside `Device-PROM` due to execution of an unintended `op::HALT`.
2. As a consequence of the cycle 116 halt, the CPU never jumped into `IFEP-Kernel`, `ColdLoadChannel` never received guest drawing opcodes, and the interactive prompt `FEP> ` was never rendered to the terminal grid.
3. Injected keyboard commands via `--send-command` were skipped because `ls.cold_load.has_prompt("FEP> ")` was never true, leaving the keyboard input queue unconsumed.
4. Error masking in `crates/xl1200-emu/src/main.rs` (lines 320–324 and lines 349–351) caught `Err("CPU is halted")` and prompt misses, exiting cleanly with code 0 instead of propagating failure.
5. In `crates/xl1200-emu/tests/e2e_fep_tests.rs` (`test_tier4_e2e_fep_prompt_and_send_command_workflow`) and `tests/m4_system_stress_tests.rs`, tests mocked guest banner/prompt drawing using test-code loops without running CPU stepping, and codified the cycle 116 halt as expected behavior.

### 1.1 Root Cause for Cycle 116 Halt
At cycle 115 (`PC=0o0777435552`), the CPU executes a fullword `CallIndirect` instruction with `cdr = CdrCode::Jump`:
```text
[CYCLE 00000115] PC=0o0777435552:even [Word: [Jump:56:0x00f80200], Inst: FULLWORD]
  OP:    CallIndirect target=0o076001000
```
In `crates/xl1200-emu/src/cpu.rs` (lines 268–277), `CallIndirect` / `IndirectPrefetch` resolves the callee entry address (`entry_addr = 0o777401000`), saves it to `reg::CONTINUATION`, and pushes the return frame with return PC `current_pc.address + 1` (`0o0777435553`).
However, line 276 then executes:
```rust
self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
```
Because it sequentially advanced `self.state.pc` to the return address rather than branching to `entry_addr`, cycle 116 stepped straight into `0o0777435553`:
```text
0o0777435553: [PACKED cdr=Next] Even: Halt SP[-179] | Odd: Block0Read SP[-143]
```
In Symbolics Ivory architecture, when any fullword call instruction (`CallCompiledEven`, `CallCompiledOdd`, `CallIndirect`, `CallGeneric`, or prefetch variants) has `word.cdr() == CdrCode::Jump`, execution transfers immediately to the callee entry point (`self.state.pc = Pc::new(entry_addr, phase)`).

### 1.2 Root Cause for Reset Vector Offset Swapping
In `crates/xl1200-emu/src/cpu.rs` (lines 73–77):
```rust
let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF;
```
Hardware XL1200 physical EPROMs (Part 115988 / 115989 in `rom.dump`) have their low 16-bit bus lines byte-swapped (`0x622b` -> `0x2b62`). Extracted standalone images (`Device-PROM`, 17,120 words) already have clean, unswapped big-endian words. Applying unconditional 16-bit byte swapping to `Device-PROM`'s reset vector (`0x00f8d13b`) turned `0xd13b` into `0x3bd1` (`0o0777435721`), entering into arbitrary packed code instead of the real function entry (`0o0777550473` in the mapped `IFEP-Kernel` space).

---

## 2. ColdLoadChannel Guest Drawing Architecture

### 2.1 Channel Memory Layout (`EmbColdLoadChannel`, Type 6)
As defined in `og2/combined-release/sys.sct/i-sys/sysdf1.lisp.~156~` (lines 937–952) and `docs/reference/macivory/substrate/Cold-Load.c` (lines 47–80):

| Offset (Words) | Field Name | Description | Value in `xl1200-emu` |
|---|---|---|---|
| `+0` | `EMB-COLD-TYPE` | Channel Type ID | `6` (`EMB_COLD_LOAD_CHANNEL_TYPE`) |
| `+1` | `EMB-COLD-UNIT` | Unit Number | `0` |
| `+2` | `EMB-COLD-NEXT` | Pointer to Next Channel | `NULL_EMB_PTR` (`0xFFFF_FFFF`) |
| `+3` | `EMB-COLD-KEYBOARD-INPUT-QUEUE` | Pointer to incoming keystroke queue | `to_emb_ptr(base_addr + 80)` |
| `+4` | `EMB-COLD-DISPLAY-OUTPUT-QUEUE` | Pointer to outgoing display command queue | `to_emb_ptr(base_addr + 200)` |
| `+5` | `EMB-COLD-DISPLAY-WIDTH` | Character width / pixel width | `80` (cols) |
| `+6` | `EMB-COLD-DISPLAY-HEIGHT` | Character height / pixel height | `24` (rows) |
| `+7` | `EMB-COLD-CHAR-WIDTH` | Pixel width of a glyph | `8` |
| `+8` | `EMB-COLD-LINE-HEIGHT` | Pixel height of a line | `16` |

### 2.2 Command Word Format in `display_output_queue`
Drawing commands sent from the guest to the host emulator over `display_output_queue` are 32-bit words:
```text
Bits <31:24>: 8-bit Opcode
Bits <23:0>:  24-bit Command Argument / Payload
```

Canonical Opcodes (octal constants from `Cold-Load.c` lines 47–57 and `cold-load-stream.lisp.~6~` lines 60–68):
- `0o0000` (`clsoDrawChar` / `0`): Draw single character. Bits `<15:0>` contain the Symbolics LispM character code.
- `0o0001` (`clsoSetCursorpos` / `1`): Set cursor position. Bits `<11:0>` contain X (horizontal pixel/character position); bits `<23:12>` contain Y (vertical line position).
- `0o0002` (`clsoClearRestOfLine` / `2`): Clear characters from cursor to end of current line.
- `0o0003` (`clsoClearRestOfWindow` / `3`): Clear from cursor line to bottom of screen.
- `0o0004` (`clsoDisplayLozengedString` / `4`): Prepare lozenged display for subsequent N characters.
- `0o0005` (`clsoLozengedChar` / `5`): Draw single inverted / lozenged character.
- `0o0012` (`clsoBeep` / `10`): Ring bell / terminal alert.
- `0o0013` (`clsoSelect` / `11`): Activate / select cold load window.
- `0o0014` (`clsoDeselect` / `12`): Deactivate / deselect window.

### 2.3 Guest Output Emission Sequence
1. In `og2/combined-release/sys.sct/sys/ifepio.lisp.~239~`:
   ```lisp
   (DEFSELECT-COLD (COLD-LOAD-STREAM-IO COLD-LOAD-STREAM-IO-DEFAULT-HANDLER)
     (:TYO (CH)
       (SYS:COLD-LOAD-STREAM-DRAW-CHARACTER CH))
     (:STRING-OUT (STRING &OPTIONAL BEGIN END) ...)
     (:CLEAR-REST-OF-LINE () (SYS:COLD-LOAD-STREAM-CLEAR-REST-OF-LINE))
     (:CLEAR-REST-OF-WINDOW () (SYS:COLD-LOAD-STREAM-CLEAR-REST-OF-WINDOW))
     (:SET-CURSORPOS (X Y) (SYS:COLD-LOAD-STREAM-SET-CURSORPOS X Y)))
   ```
2. Low-level driver calls `wired-emb-queue-put` in `og2/combined-release/sys.sct/embedding/emb-queue.lisp.~35~`:
   ```lisp
   (defwiredfun wired-emb-queue-put (queue element)
     (with-embedded-queue-slots (queue element-size queue-size queue-put queue-take)
       (%memory-write (emb-queue-location queue queue-put) element)
       (let ((new-put (let ((put (1+ queue-put))) (if (< put queue-size) put 0))))
         (loop while (= queue-take new-put) do (setq queue-take (emb-queue-take-index queue)))
         (setf (emb-queue-put-index queue) new-put)
         (when (= (emb-queue-take-index queue) queue-put)
           (send-emb-signal (emb-queue-signal queue))))))
   ```
3. Host emulator processes pending commands in `crates/xl1200-emu/src/life_support/cold_load.rs`:
   `ColdLoadChannel::poll()` reads words via `self.display_queue.take_word(bus)`.
   `process_display_word()` updates `self.terminal: TerminalState`:
   - `DrawChar`: `self.terminal.draw_char(ch)`
   - `SetCursorpos`: `self.terminal.set_cursor(x, y)`
   - `ClearRestOfLine`: `self.terminal.clear_rest_of_line()`
   - `ClearRestOfWindow`: `self.terminal.clear_rest_of_window()`

---

## 3. FEP Command Loop & Keyboard Queue Ingestion

### 3.1 Host Keystroke Injection Protocol
Reference: `docs/reference/macivory/substrate/Cold-Load.c` (lines 580–594) and `IFEP.c` (lines 228–238).
1. The host constructs a 32-bit input word:
   ```c
   command = ((long)clsoInputChar << 24) | (long)lispm_char_code;
   ```
   where `clsoInputChar` is `0o0200` (`0x80`).
2. Characters are converted from ASCII to Symbolics LispM encoding:
   - Regular ASCII `0o40..=0o176`: mapped 1:1.
   - Return (`\r`): `0o215` (`141`).
   - Linefeed (`\n`): `0o212` (`138`).
   - Tab (`\t`): `0o211` (`137`).
   - Backspace / Rubout (`\x08` / `\x7f`): `0o210` / `0o177`.
   - Abort / Escape (`\x1b`): `0o237`.
3. In `cold_load.rs` (`send_key`):
   ```rust
   let command = (ColdLoadOpcode::InputChar.to_u32() << 24) | (lispm_char & 0xFF_FFFF);
   let was_empty = self.keyboard_queue.filled(bus) == 0;
   let ok = self.keyboard_queue.put_word(bus, command);
   if ok && was_empty {
       let comm_base = Address(EMB_COMM_AREA_ADDRESS);
       let cur = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
       bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, cur | 1));
   }
   ```

### 3.2 Guest Command Loop & Ingestion Flow
1. In `og2/combined-release/sys.sct/sys/cold-load-stream.lisp.~6~` (`COLD-LOAD-STREAM-RUBOUT-HANDLER-TYI`):
   The guest loops calling `COLD-LOAD-STREAM-IO :TYI`.
2. `COLD-LOAD-STREAM-IO :TYI` calls `KBD-GET-HARDWARE-CHAR-COLD`, which executes `wired-emb-queue-take` on `emb-cold-keyboard-input-queue`:
   ```lisp
   (defwiredfun wired-emb-queue-take (queue)
     (with-embedded-queue-slots (queue element-size queue-size queue-put queue-take)
       (when (/= queue-put queue-take)
         (prog1
           (%memory-read (emb-queue-location queue queue-take))
           (setf (emb-queue-take-index queue)
                 (let ((take (1+ queue-take))) (if (< take queue-size) take 0)))))))
   ```
3. The guest reads `(clsoInputChar << 24) | lispm_char`.
4. The character is echoed back to the screen via `COLD-LOAD-STREAM-IO :TYO CH` (writing to `display_output_queue`).
5. When the user completes the command with Return (`0o215`), the rubout handler returns the string (e.g. `"Show Status"`).
6. The FEP kernel dispatches the command string to its command table, executes the command handler (e.g. printing system version, memory partitions, coprocessor status), writes results to the cold load stream, and then prints a new prompt (`FEP> `).

---

## 4. Remediation Plan for `crates/xl1200-emu/src/main.rs`

### 4.1 Deficiencies in Current Implementation
1. **Masked CPU Halts** (lines 320–324):
   ```rust
   Err(ref e) if e == "CPU is halted" => {
       println!("[*] CPU halted at cycle {}. Stopping batch execution.", dbg.cpu.state.cycle_count);
       break;
   }
   ```
   Converting `Err("CPU is halted")` to `break` causes `main()` to return `Ok(())` (exit code 0), disguising abnormal execution failure as success.
2. **Evasion on Missed Prompts** (lines 349–351):
   ```rust
   } else if !command_injected {
       println!("[*] Note: FEP> prompt was not reached during batch execution; command {:?} was not injected.", cmd);
   }
   ```
   If `--send-command` is passed but the prompt is never reached, exiting with 0 circumvents test suites and command-line automation.
3. **Queue Ingestion Incomplete**:
   If a command is injected but the CPU halts or exhausts steps before consuming all characters, `main.rs` does not report a nonzero exit code.

### 4.2 Proposed Remediation for `main.rs`
1. When stepping instructions in batch mode, any `Err(e)` (including `"CPU is halted"`) must terminate with an error unless batch stepping was explicitly completed:
   ```rust
   match dbg.step_instruction() {
       Ok(hit_bp) => {
           if hit_bp {
               println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
               break;
           }
       }
       Err(e) => {
           return Err(anyhow::anyhow!("CPU execution error at cycle {}: {}", dbg.cpu.state.cycle_count, e));
       }
   }
   ```
2. When `--send-command <CMD>` is provided:
   - Require that `ls.cold_load.has_prompt("FEP> ")` is reached within the step budget. If not reached, return:
     `anyhow::bail!("FEP> prompt was not reached during batch execution; command {:?} could not be injected", cmd);`
   - After injection, step until `ls.cold_load.pending_keys.is_empty() && ls.cold_load.keyboard_queue.filled(&dbg.bus) == 0`. If not drained within the budget or if CPU halts, return:
     `anyhow::bail!("Injected command {:?} was not consumed by FEP keyboard queue within step budget", cmd);`

---

## 5. Remediation Plan for Integration & Stress Tests

### 5.1 Remediation of `test_tier4_e2e_fep_prompt_and_send_command_workflow`
Currently in `crates/xl1200-emu/tests/e2e_fep_tests.rs` (lines 616–653):
- The test uses `RomImage::empty()`, does not instantiate a `Debugger` or `Cpu`, manually calls `ls.cold_load.terminal.draw_char(c)` to inject the banner string, calls `send_command`, and manually drains the queue with `keyboard_queue.take_word`.
- **Remediation Specification**:
  1. Load `Device-PROM` into `RomImage` and map `IFEP-Kernel` via `LifeSupportManager::init(&mut bus, HostPersonality::MacIvory, Some(&kernel_path), ...)`.
  2. Instantiate `Debugger::new(bus)` with the CPU starting at the reset vector.
  3. Step the CPU until `ls.cold_load.has_prompt("FEP> ")` is detected (or up to a reasonable cycle threshold, e.g. 5,000 cycles).
  4. Assert that `ls.cold_load.has_prompt("FEP> ")` is `true`, rendered genuinely by guest drawing opcodes.
  5. Call `ls.cold_load.send_command(&mut dbg.bus, "Show Status")`.
  6. Step the CPU further for up to 1,000 cycles.
  7. Assert that `ls.cold_load.keyboard_queue.filled(&dbg.bus) == 0`, proving authentic CPU instruction-driven queue draining.
  8. Assert that the terminal screen contains the command echo or response output.

### 5.2 Remediation of `m4_system_stress_tests.rs`
1. **`test_m4_authentic_rom_step_to_cycle_116_halt_and_resilience`**:
   - Rewrite this test to remove assertions that cycle 116 halts on `op::HALT`.
   - Rename to `test_m4_authentic_rom_step_past_cycle_116_into_kernel`.
   - Step cycles 1 through 500+ past cycle 115 (`0o0777435552`) to verify that the CPU smoothly branches to `0o777401000` and enters `IFEP-Kernel` without halting.
2. **`test_m4_prompt_detection_and_command_injection_lifecycle`**:
   - Retain queue data structure boundary tests, but clearly label them as mock queue unit tests, and add an authentic CPU-driven lifecycle test verifying that the CPU drives the prompt and queue drain.

---

## 6. Concrete Code Proposal Snippets

### 6.1 `crates/xl1200-emu/src/cpu.rs`
#### A. Branch on `CdrCode::Jump` in Fullword Calls (Lines 255–284)
```rust
// Before:
DataType::CallCompiledEven | DataType::CallCompiledEvenPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let target_addr = Self::resolve_target_address(word.data());
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::EvenPc, target_addr.0));
    self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
}
...
DataType::CallIndirect | DataType::IndirectPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let phys_addr = Self::resolve_target_address(word.data());
    let target_fn = bus.read_word(phys_addr);
    let (entry_addr, phase) = Self::resolve_function_entry(target_fn, phys_addr);
    let phase_tag = if phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, phase_tag, entry_addr.0));
    self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
}

// After:
DataType::CallCompiledEven | DataType::CallCompiledEvenPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let target_addr = Self::resolve_target_address(word.data());
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::EvenPc, target_addr.0));
    if word.cdr() == CdrCode::Jump {
        self.state.pc = Pc::new(target_addr, Phase::Even);
    } else {
        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
    }
}
DataType::CallCompiledOdd | DataType::CallCompiledOddPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let target_addr = Self::resolve_target_address(word.data());
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::OddPc, target_addr.0));
    if word.cdr() == CdrCode::Jump {
        self.state.pc = Pc::new(target_addr, Phase::Odd);
    } else {
        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
    }
}
DataType::CallIndirect | DataType::IndirectPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let phys_addr = Self::resolve_target_address(word.data());
    let target_fn = bus.read_word(phys_addr);
    let (entry_addr, phase) = Self::resolve_function_entry(target_fn, phys_addr);
    let phase_tag = if phase == Phase::Odd { DataType::OddPc } else { DataType::EvenPc };
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, phase_tag, entry_addr.0));
    if word.cdr() == CdrCode::Jump {
        self.state.pc = Pc::new(entry_addr, phase);
    } else {
        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
    }
}
DataType::CallGeneric | DataType::GenericPrefetch => {
    let ret_pc = Pc::new(current_pc.address + 1, Phase::Even);
    self.push_call_frame(bus, ret_pc);
    let target_addr = Self::resolve_target_address(word.data());
    self.registers.write(reg::CONTINUATION, Word::new(CdrCode::Next, DataType::GenericFunction, target_addr.0));
    if word.cdr() == CdrCode::Jump {
        self.state.pc = Pc::new(target_addr, Phase::Even);
    } else {
        self.state.pc = Pc::new(current_pc.address + 1, Phase::Even);
    }
}
```

#### B. Reset Vector Byte-Swapping Scope (Lines 71–80)
```rust
// Before:
let reset_word = bus.read_word(Address::RESET_PC);
if reset_word.tag() == DataType::CompiledFunction {
    let raw_data = reset_word.data();
    // Hardware reset vector in EPROMs has byte-swapped low 16-bit offset
    let target_idx = (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF;
    let target_addr = Address::BOOT_ROM_START + target_idx;
    self.state.pc = Pc::new(target_addr, Phase::Even);
} else { ... }

// After:
let reset_word = bus.read_word(Address::RESET_PC);
if reset_word.tag() == DataType::CompiledFunction {
    let raw_data = reset_word.data();
    // Physical hardware EPROMs (e.g. fep330 rom.dump with 26,214 words) have low 16-bit bus byte-swapped.
    // Extracted big-endian images (Device-PROM) have unswapped 32-bit payloads.
    let is_physical_eprom = bus.rom.word_count() > 17120 && bus.rom.word_count() <= 26214;
    let target_idx = if is_physical_eprom {
        (((raw_data & 0xFF) << 8) | ((raw_data >> 8) & 0xFF)) & 0x7_FFFF
    } else {
        raw_data & 0x7_FFFF
    };
    let target_addr = Address::BOOT_ROM_START + target_idx;
    self.state.pc = Pc::new(target_addr, Phase::Even);
} else { ... }
```

### 6.2 `crates/xl1200-emu/src/main.rs`
```rust
// Before (Lines 319-325 & 349-352):
match dbg.step_instruction() {
    Ok(hit_bp) => {
        if hit_bp {
            println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
            break;
        }
    }
    Err(ref e) if e == "CPU is halted" => {
        println!("[*] CPU halted at cycle {}. Stopping batch execution.", dbg.cpu.state.cycle_count);
        break;
    }
    Err(e) => return Err(anyhow::anyhow!(e)),
}
...
} else if !command_injected {
    println!("[*] Note: FEP> prompt was not reached during batch execution; command {:?} was not injected.", cmd);
}

// After:
match dbg.step_instruction() {
    Ok(hit_bp) => {
        if hit_bp {
            println!("[*] Breakpoint hit at: {}", dbg.cpu.state.pc.address);
            break;
        }
    }
    Err(e) => {
        return Err(anyhow::anyhow!("CPU execution error at cycle {}: {}", dbg.cpu.state.cycle_count, e));
    }
}
...
if let Some(cmd) = &args.send_command {
    if !command_injected {
        anyhow::bail!("FEP> prompt was not reached during batch execution; command {:?} was not injected", cmd);
    }
    if !command_consumed {
        anyhow::bail!("Injected command {:?} was not consumed by FEP keyboard queue within step budget", cmd);
    }
}
```

---

## 7. Verification Method

Once implemented by the implementation agent, verify as follows:

1. **Verify Stepping Past Reset Vector and Cycle 116**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui
   ```
   *Expected outcome*: Cycle 115 CallIndirect branches to `0o777401000`. Cycle 116 executes `Endp` instead of `Halt`. Stepping completes all 500 cycles without halting, advancing through `Device-PROM` into `IFEP-Kernel`.

2. **Verify Authentic Prompt Rendering and Command Consumption**:
   ```bash
   nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 5000 -t --no-gui
   ```
   *Expected outcome*: The guest CPU renders the FEP banner and `FEP> ` prompt to the terminal grid via `ColdLoadChannel` display opcodes. The command `"Show Status"` is injected and subsequently consumed from `keyboard_input_queue` by the guest FEP command loop. Final cycle count exceeds 116, and the command output is rendered.

3. **Verify Clean Test Suite Execution**:
   ```bash
   nix develop --command cargo test --workspace
   ```
   *Expected outcome*: All tests pass, including the rewritten real-CPU `test_tier4_e2e_fep_prompt_and_send_command_workflow` and stress tests.
