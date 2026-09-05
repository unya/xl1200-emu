# Survey Report R3: Cold Load Console Drawing & Keyboard Queue Interaction

**Author**: Survey Explorer 3  
**Date**: 2026-09-05  
**Mission**: Architectural survey, gap analysis, and implementation roadmap for Requirement R3 (Cold Load Console Drawing & Keyboard Queue Interaction).  
**Target Repository**: `xl1200-emu` (Ivory coprocessor / MacIvory / UX1200 emulator)

---

## 1. Executive Summary

Requirement R3 specifies bidirectional interaction between the emulated Ivory CPU/guest software and the host life-support console:
1. **Console Drawing**: Guest FEP/cold-load drawing opcodes emitted to `ColdLoadChannel` (Type 6) `display_output_queue` must be decoded and rendered into an 80x24 cell terminal grid (`TerminalState`) and stdout, including startup banner text and the interactive prompt (`FEP> `).
2. **Keyboard Interaction**: Keystrokes injected into `keyboard_input_queue` must be properly formatted with the Symbolics `clsoInputChar` (0o0200) opcode and LispM character codes, signaled to the guest via `HOST_TO_GUEST_SIGNALS`, and consumed by the FEP command loop.
3. **Command Injection**: Injected commands via `--send-command "Show Status"` must be synchronized with prompt readiness and verified as consumed and executed.

Our investigation of the codebase (`crates/xl1200-emu`), recovered MacIvory C substrate sources (`docs/reference/macivory/substrate/`), OpenGenera 2.0 system sources (`og2/combined-release/sys.sct/sys/cold-load-stream.lisp`, `ifepio.lisp`), and the Linux VLM implementation (`linux-vlm/life-support/cold_load.c`) revealed several **critical discrepancies and bugs** in the existing Rust implementation in `crates/xl1200-emu/src/life_support/cold_load.rs`. The most severe is an opcode extraction bug where `cold_load.rs` shifts 32-bit command words right by 16 bits instead of 24 bits, which silently breaks every opcode except `DrawChar` (which only matched by coincidence because opcode 0 shifted by 16 remains 0).

Fixing these issues is straightforward and well-scoped. This report provides the complete architectural ground truth, gap analysis, test suite strategy, and recommended implementation milestones.

---

## 2. Cold Load Stream Channel Architecture

### 2.1 Shared Memory Contract & Channel Location
In MacIvory and UX1200 coprocessor mode, virtual device channels are linked in a singly linked list originating at `embCommunicationArea.channel_table` (`0o001011000 + 21`):
- `ColdLoadChannel` is the first channel in the list, located at physical address **`0o001012000`** (`LifeSupportManager::COLD_LOAD_ADDR`).
- `ColdLoadChannel.type` = **6** (`EmbColdLoadChannelType` / `EMB_COLD_LOAD_CHANNEL_TYPE`).
- `ColdLoadChannel.unit` = 0.
- `ColdLoadChannel.next` points to `ConsoleChannel` at `0o001013000`.

### 2.2 Channel Structure Definition (`embed.h` vs `cold_load.rs`)
In `docs/reference/macivory/substrate/embed.h` (lines 569–599) and `linux-vlm/life-support/embed.h` (lines 631–655), `EmbColdLoadChannel` is defined as:

```c
typedef struct {
  long type;                               /* 0: EmbColdLoadChannelType (6) */
  long unit;                               /* 1: 0 (not used) */
  EmbPtr next;                             /* 2: Link to next channel in list */
  EmbPtr keyboard_input_queue;             /* 3: EmbPtr to keyboard input queue */
  EmbPtr display_output_queue;            /* 4: EmbPtr to display output queue */
  long display_width;                      /* 5: Width in pixels or character cells */
  long display_height;                     /* 6: Height in pixels or character lines */
  long character_width;                    /* 7: Width of a single character */
  long line_height;                        /* 8: Height of a single line */
  struct {                                 /* 9..76: Progress note (FEP / Lisp) */
    long numerator;                        /* 9: Numerator of progress fraction */
    long denominator;                      /* 10: Denominator of progress fraction */
    long string_total_size;                /* 11: Max size (ColdLoadProgressStringSize = 256) */
    long string_length;                    /* 12: Current string length */
    char string[ColdLoadProgressStringSize];/* 13..76: Text buffer (256 bytes = 64 words) */
  } progress_note;
  /* Remaining fields are host private: queue pointers, history, blinker state */
} EmbColdLoadChannel;
```

#### Memory Layout Conflict in `cold_load.rs`
In `crates/xl1200-emu/src/life_support/cold_load.rs` (lines 102–106):
```rust
let kbd_queue_addr = base_addr + 32;
let dsp_queue_addr = base_addr + 96;
```
Notice that the channel header with `progress_note` occupies words `0..=76` (77 words). Placing `kbd_queue_addr` at `base_addr + 32` overlaps words `32..=41` directly over `progress_note.string[76..115]`.
Between `COLD_LOAD_ADDR` (`0o001012000`) and `CONSOLE_ADDR` (`0o001013000`), there are `0o1000` = 512 32-bit words allocated.
**Required Fix**:
- Header: words `0..=79` (80 words)
- Keyboard input queue (`kbd_queue_addr`): `base_addr + 80` (5 header words + 100 elements = 105 words, ending at 185)
- Display output queue (`dsp_queue_addr`): `base_addr + 200` (5 header words + 100 elements = 105 words, ending at 305)

### 2.3 Queue Layout (`EmbQueue`)
Circular queues adhere to the universal `EmbQueue` layout (`crates/xl1200-emu/src/life_support/queue.rs`):
- Word 0: `element_size` (4 bytes)
- Word 1: `queue_size` (100 elements)
- Word 2: `put_index` (head)
- Word 3: `take_index` (tail)
- Word 4: `signal` (-1 if unassigned)
- Words 5..: Element ring buffer

---

## 3. Drawing Opcodes & Terminal Grid Rendering

### 3.1 Ground Truth Opcode Specification
From `docs/reference/macivory/substrate/Cold-Load.c` (lines 47–58) and `og2/combined-release/sys.sct/sys/cold-load-stream.lisp.~6~` (lines 62–73):

```lisp
;;; Characters sent over the line are 32 bits, the top 8 bits are the opcode
;;; and the low 24 bits the argument(s).
(DEFCONSTANT *COLD-LOAD-OP-DRAW-CHAR* 0)               ; 0o0000
(DEFCONSTANT *COLD-LOAD-OP-SET-CURSORPOS* 1)          ; 0o0001
(DEFCONSTANT *COLD-LOAD-OP-CLEAR-REST-OF-LINE* 2)     ; 0o0002
(DEFCONSTANT *COLD-LOAD-OP-CLEAR-REST-OF-WINDOW* 3)   ; 0o0003
(DEFCONSTANT *COLD-LOAD-OP-DISPLAY-LOZENGED-STRING* 4); 0o0004
(DEFCONSTANT *COLD-LOAD-OP-LOZENGED-CHAR* 5)          ; 0o0005
(DEFCONSTANT *COLD-LOAD-OP-BEEP* 12)                  ; 0o0012 = 10
(DEFCONSTANT *COLD-LOAD-OP-SELECT* 13)                ; 0o0013 = 11
(DEFCONSTANT *COLD-LOAD-OP-DESELECT* 14)              ; 0o0014 = 12

(DEFCONSTANT *COLD-LOAD-OP-INPUT-CHAR* 200)           ; 0o0200 = 128 (0x80)
(DEFCONSTANT *COLD-LOAD-OP-SET-SIZE* 201)             ; 0o0201 = 129 (0x81)
```

### 3.2 Detailed Opcode Processing Logic

| Opcode | Octal | Word Format `<31:24>` / `<23:0>` | Semantics & Action |
|:---|:---:|:---|:---|
| **`DrawChar`** | `0o0000` | Opcode `0x00`, `data = char_code` | Converts LispM char to ASCII. Writes to `terminal.grid[cursor_y][cursor_x]`, advances `cursor_x`, wraps/scrolls at boundary. Flushes to stdout if `print_to_stdout` enabled. |
| **`SetCursorpos`** | `0o0001` | Opcode `0x01`, `x = data & 0xFFF`, `y = (data >> 12) & 0xFFF` | Clamps coordinates to `[0..79]`, `[0..23]` (scaling by `character_width`/`line_height` if in pixels). Updates `terminal.cursor_x`, `terminal.cursor_y`. Emits ANSI `\x1b[{y+1};{x+1}H` to stdout. |
| **`ClearRestOfLine`**| `0o0002` | Opcode `0x02` | Clears cells from `cursor_x` to column 79 on line `cursor_y`. Emits ANSI `\x1b[K` to stdout. |
| **`ClearRestOfWindow`**| `0o0003` | Opcode `0x03` | Clears from `cursor_x` to end of current line, and clears all subsequent lines `cursor_y + 1 .. 23`. Emits ANSI `\x1b[J` to stdout. |
| **`DisplayLozengedString`**| `0o0004` | Opcode `0x04`, `count = data` | Sets `lozenged_characters_left = count`. The next `count` characters drawn receive lozenge highlight styling. |
| **`LozengedChar`** | `0o0005` | Opcode `0x05`, `data = char_code` | Draws single character with `lozenged = true` and `inverse = true`. Outputs `[{ch}]` or `\x1b[7m{ch}\x1b[0m` to stdout. |
| **`Beep`** | `0o0012` | Opcode `0x0A` | Triggers visual bell (`terminal.bell_active = true`) and emits `\x07` to stdout. |
| **`Select`** | `0o0013` | Opcode `0x0B` | Marks window as selected/active. |
| **`Deselect`** | `0o0014` | Opcode `0x0C` | Marks window as deselected/inactive. |

### 3.3 Critical Bugs Identified in `cold_load.rs`

#### Bug 1: Incorrect Opcode Bit Shift
In `crates/xl1200-emu/src/life_support/cold_load.rs` (lines 176–178):
```rust
// CURRENT DEFECTIVE CODE:
let opcode_val = (word_val >> 16) & 0xFFFF;
let arg = word_val & 0xFFFF;
let opcode = ColdLoadOpcode::from(opcode_val);
```
- When the guest emits `SetCursorpos` (`0x0100_0000`), `word_val >> 16` produces `0x0100` (`256` = `0o400`).
- `ColdLoadOpcode::from(0o400)` matches `other => ColdLoadOpcode::Unknown(other)`.
- **Result**: `SetCursorpos`, `ClearRestOfLine`, `ClearRestOfWindow`, `Beep`, `Select`, `Deselect` are **all completely ignored**!
- **Required Fix**:
```rust
let opcode_val = (word_val >> 24) & 0xFF;
let arg = word_val & 0x00FF_FFFF;
let opcode = ColdLoadOpcode::from(opcode_val);
```

#### Bug 2: Defective `SetCursorpos` Argument Extraction
In `crates/xl1200-emu/src/life_support/cold_load.rs` (lines 190–194):
```rust
// CURRENT DEFECTIVE CODE:
ColdLoadOpcode::SetCursorpos => {
    let x = ((arg >> 8) & 0xFF) as usize;
    let y = (arg & 0xFF) as usize;
    self.terminal.set_cursor(x, y);
}
```
In Symbolics C sources (`Cold-Load.c` lines 732–735) and `linux-vlm/cold_load.c` (lines 1327–1330):
- `x` is in bits `<11:0>` (`arg & 0xFFF`)
- `y` is in bits `<23:12>` (`(arg >> 12) & 0xFFF`)
- If the channel is initialized with pixel dimensions (`char_width = 8`, `line_height = 16`), `x` and `y` represent pixel offsets and must be divided by font width/height to get cell indices. If initialized with cell dimensions (`char_width = 1`, `line_height = 1`), they are direct character coordinates.
- **Required Fix**:
```rust
ColdLoadOpcode::SetCursorpos => {
    let raw_x = (arg & 0xFFF) as usize;
    let raw_y = ((arg >> 12) & 0xFFF) as usize;
    let (char_w, line_h) = self.cell_dimensions(bus);
    let col = if char_w > 1 { raw_x / char_w } else { raw_x };
    let row = if line_h > 1 { raw_y / line_h } else { raw_y };
    self.terminal.set_cursor(col, row);
    if self.print_to_stdout {
        print!("\x1b[{};{}H", self.terminal.cursor_y + 1, self.terminal.cursor_x + 1);
    }
}
```

#### Bug 3: Missing LispM-to-ASCII Output Translation
`cold_load.rs` implements `ascii_to_lispm_char` (for input), but lacks `lispm_to_ascii_char` (for output).
From `docs/reference/macivory/substrate/ASCII-LispM-Code-Conversions.c`:
- `0o215` (141) = LispM Return (`\r`)
- `0o212` (138) = LispM Line (`\n`)
- `0o211` (137) = LispM Tab (`\t`)
- `0o210` (136) = LispM Backspace (`\x08`)
- `0o214` (140) = LispM Page / Form Feed (`\x0c`)
- `0o177` (127) = LispM Rubout

Currently, when the FEP prints Return (`0o215`), `cold_load.rs` does:
```rust
let ch = (arg & 0xFF) as u8 as char; // ch = '\u{8d}'
self.terminal.draw_char(ch);
```
Because `'\u{8d}'` is neither `'\r'` nor `'\n'`, `terminal.draw_char` treats it as a printable character: it does not reset `cursor_x` to 0 and does not advance `cursor_y`. All printed lines pile up horizontally on the first line!
- **Required Fix**: Implement `lispm_to_ascii_char(code: u32) -> char` and apply it to every character drawn via `DrawChar` and `LozengedChar`.

---

## 4. Banner & Prompt (`FEP> `) Detection

### 4.1 FEP Cold Boot Console Flow
During IFEP cold boot:
1. `Device-PROM` initializes communication areas and loads `IFEP-Kernel`.
2. `IFEP-Kernel` executes `INITIALIZE-COLD-LOAD-STREAM` (`sys/ifepio.lisp`), querying channel width and height.
3. It prints the startup banner (e.g. `MacIvory Front End Processor Release 330.0`).
4. It calls `COLD-LOAD-DISPLAY-PROMPT` to output `FEP> ` into `display_output_queue`.
5. It enters the listener loop, awaiting input from `keyboard_input_queue`.

### 4.2 Terminal Text Inspection API
To support automated verification and interactive scripting, `TerminalState` and `ColdLoadChannel` must expose helper methods:

```rust
impl TerminalState {
    /// Return the entire 80x24 screen as a multiline newline-terminated string.
    pub fn screen_text(&self) -> String {
        let mut out = String::with_capacity(TERM_ROWS * (TERM_COLS + 1));
        for row in 0..TERM_ROWS {
            let line: String = self.grid[row].iter().map(|c| c.ch).collect();
            out.push_str(line.trim_end());
            out.push('\n');
        }
        out
    }

    /// Return text content of a specific row.
    pub fn line_text(&self, row: usize) -> String {
        if row < TERM_ROWS {
            self.grid[row].iter().map(|c| c.ch).collect::<String>().trim_end().to_string()
        } else {
            String::new()
        }
    }

    /// Check if the screen currently contains a given substring (e.g. "FEP> ").
    pub fn contains_text(&self, needle: &str) -> bool {
        self.screen_text().contains(needle)
    }

    /// Check if the prompt is present near the cursor position.
    pub fn has_prompt(&self, prompt: &str) -> bool {
        self.contains_text(prompt)
    }
}
```

---

## 5. Keyboard Input Queue & Command Injection

### 5.1 Keystroke Encoding & Delivery Contract
Host input delivery requires:
1. Translating host ASCII character to Symbolics LispM code via `ascii_to_lispm_char(ch)`.
2. Constructing the 32-bit command word:
   ```rust
   let command = (ColdLoadOpcode::InputChar.to_u32() << 24) | (lispm_code & 0x00FF_FFFF);
   ```
   `ColdLoadOpcode::InputChar.to_u32()` = `0o0200` = `0x80`.
3. Putting the word into `ColdLoadChannel.keyboard_queue`.
4. If the queue was previously empty, asserting the host-to-guest signal:
   ```rust
   // Assert bit 0 of HOST_TO_GUEST_SIGNALS (0o001011000 + slot 19)
   let cur = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
   bus.write_word(comm_base + slot::HOST_TO_GUEST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, cur | 1));
   ```

### 5.2 Command Injection Mechanism (`--send-command`)

#### Vulnerability in Current CLI
In `crates/xl1200-emu/src/main.rs` (lines 243–251):
```rust
if let Some(cmd) = &args.send_command {
    if let Some(ref mut ls) = dbg.life_support {
        for ch in cmd.chars() {
            ls.cold_load.inject_keystroke(ch);
        }
        ls.cold_load.inject_keystroke('\r');
        println!("[*] Queued command to FEP console: {:?}", cmd);
    }
}
```
All keystrokes are enqueued into `pending_keys` at cycle 0. On cycle 1, `cold_load.poll()` flushes all characters into `keyboard_queue`.
However:
- The Ivory CPU at cycle 1 is only at the reset vector (`0o777400100`).
- If the FEP bootloader flushes or resets queues upon initialization (`ResetOutgoingQueue(ch->keyboard_input_queue_ptr)` in `reset.c`), the queued keystrokes will be wiped out before the FEP command loop ever starts listening!

#### Required Design: Synchronized / Delayed Command Injection
The emulator should support two modes of injection:
1. **Prompt-Triggered Injection**:
   Keep the command in `pending_command: Option<String>`. During the execution loop (`dbg.step_instruction()`), once `ls.cold_load.terminal.has_prompt("FEP> ")` becomes true, automatically inject the command keystrokes.
2. **Immediate / Safe Retrying Injection**:
   If the guest status transitions to `GuestStatus::Running` (`0o001011000 + 46`), inject keystrokes once the FEP command loop is ready.

### 5.3 Verifying Command Consumption
Consumption verification criteria:
1. **Queue Drain**: `cold_load.keyboard_queue.filled(bus) == 0`. The guest's `take_index` has advanced past all injected characters.
2. **Echo Verification**: The FEP command loop echoes each character back via `DrawChar` to the console. The characters appear on the terminal grid.
3. **Execution & New Prompt**: When `\r` is processed, the FEP executes the command (e.g. `Show Status`), writes the output text into `display_output_queue`, and prints a new `FEP> ` prompt.

---

## 6. Gap Analysis Matrix

| Item | Component | Current Implementation (`xl1200-emu`) | Reference Specification (`embed.h`, `Cold-Load.c`, `ifepio.lisp`) | Severity | Fix Complexity |
|:---|:---|:---|:---|:---:|:---:|
| **G1** | Opcode Decoding | `(word_val >> 16) & 0xFFFF` (`cold_load.rs:176`) | `(word_val >> 24) & 0xFF` (`Cold-Load.c:717`, `cold_load.c:1309`) | **Critical (P0)** | 1 line |
| **G2** | Argument Masking | `word_val & 0xFFFF` (`cold_load.rs:177`) | `word_val & 0x00FF_FFFF` (`Cold-Load.c:718`) | **Critical (P0)** | 1 line |
| **G3** | `SetCursorpos` Unpacking | `x = (arg >> 8) & 0xFF`, `y = arg & 0xFF` (`cold_load.rs:191`) | `x = arg & 0xFFF`, `y = (arg >> 12) & 0xFFF` (`Cold-Load.c:732`) | **Critical (P0)** | Localized |
| **G4** | LispM-to-ASCII Output | Missing; raw byte converted to char (`cold_load.rs:182`) | Must translate `0o215` -> `\r`, `0o212` -> `\n`, `0o211` -> `\t` | **High (P1)** | Helper fn |
| **G5** | Unhandled Opcodes | `DisplayLozengedString`, `Select`, `Deselect` dropped | Full opcode dispatch with lozenge count tracking | **Medium (P2)** | Localized |
| **G6** | Header/Queue Overlap | `kbd_q` at `+32`, `dsp_q` at `+96` collides with `progress_note` | Place `kbd_q` at `+80`, `dsp_q` at `+200` | **High (P1)** | Address change |
| **G7** | Terminal Text Query API | Missing `screen_text()`, `line_text()`, `has_prompt()` | Implement string extraction methods on `TerminalState` | **High (P1)** | New methods |
| **G8** | `--send-command` Timing | Keystrokes pushed at cycle 0, vulnerable to boot reset | Hold command until `FEP> ` prompt or running state | **High (P1)** | Logic update |
| **G9** | Automated Test Coverage | 6 basic tests, zero opcode decoding/polling tests | Comprehensive unit & integration tests | **Medium (P2)** | New test suite |

---

## 7. Test Suite Strategy & Verification Plan

### 7.1 Unit Tests for `ColdLoadChannel` & `TerminalState`
Add the following automated unit tests in `crates/xl1200-emu/src/life_support/cold_load.rs`:

1. **`test_cold_load_opcode_decoding_and_dispatch`**:
   - Write commands to `display_output_queue`:
     - `DrawChar('A')` -> `(0 << 24) | 0x41`
     - `SetCursorpos(10, 5)` -> `(1 << 24) | (5 << 12) | 10`
     - `ClearRestOfLine` -> `(2 << 24)`
     - `ClearRestOfWindow` -> `(3 << 24)`
     - `LozengedChar('X')` -> `(5 << 24) | 0x58`
   - Call `cold_load.poll(&mut bus)`.
   - Verify that cursor moved to `(10, 5)`.
   - Verify that cells contain expected characters and lozenge flags.

2. **`test_lispm_to_ascii_newline_and_scrolling`**:
   - Write `"Line 1"` followed by LispM Return `0o215` (`(0 << 24) | 0o215`).
   - Write `"Line 2"`.
   - Call `cold_load.poll(&mut bus)`.
   - Verify `terminal.line_text(0) == "Line 1"`.
   - Verify `terminal.line_text(1) == "Line 2"`.

3. **`test_prompt_detection_and_command_injection`**:
   - Emit `"FEP> "` into `display_output_queue`.
   - Call `cold_load.poll(&mut bus)`.
   - Assert `cold_load.terminal.has_prompt("FEP> ") == true`.
   - Inject `"Show Status"`.
   - Assert `cold_load.keyboard_queue.filled(&bus) == 12` ("Show Status\r").
   - Simulate guest reading the 12 words and assert `cold_load.keyboard_queue.filled(&bus) == 0`.

### 7.2 CLI Verification Commands
Validate end-to-end emulator CLI behavior with:

```bash
# 1. Run all workspace tests
nix develop --command cargo test

# 2. Run MacIvory emulator batch step with Send Command
nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui
```

---

## 8. Recommended Implementation Milestones

### Milestone 1: Fix Core Opcode Decoding & Character Conversions (P0)
- Change `opcode_val` shift from `>> 16` to `>> 24`, mask `& 0xFF`.
- Change `arg` mask to `& 0x00FF_FFFF`.
- Fix `SetCursorpos` parameter extraction (`raw_x = arg & 0xFFF`, `raw_y = (arg >> 12) & 0xFFF`).
- Add `lispm_to_ascii_char` and integrate into `draw_char` and `stdout` printing.
- Handle `DisplayLozengedString`, `Select`, `Deselect`.

### Milestone 2: Channel Header Memory Layout Alignment (P1)
- Relocate `kbd_queue_addr` to `base_addr + 80` and `dsp_queue_addr` to `base_addr + 200` to prevent collision with `progress_note`.
- Ensure queue sizes are set to `ColdLoadInputQueueSize = 100` and `ColdLoadOutputQueueSize = 100`.

### Milestone 3: Terminal Inspection & Prompt Detection API (P1)
- Add `screen_text()`, `line_text(row)`, `contains_text(needle)`, and `has_prompt(prompt)` to `TerminalState`.
- Expose console output capture buffer for headless test harnesses.

### Milestone 4: Synchronized Command Injection in CLI (P1)
- Update `main.rs` batch/interactive loops:
  - If `--send-command` is provided, hold command in `pending_command`.
  - When `terminal.has_prompt("FEP> ")` is detected (or upon reaching `RunningGuestStatus`), deliver keystrokes.
  - Log verification of queue consumption and echo.

### Milestone 5: Test Suite Expansion & Validation (P2)
- Add unit tests for opcode decoding, cursor positioning, and prompt detection in `crates/xl1200-emu/src/life_support/cold_load.rs`.
- Run full test suite (`cargo test`) to ensure zero regressions.
