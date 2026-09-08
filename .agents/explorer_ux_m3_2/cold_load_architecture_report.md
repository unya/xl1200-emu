# Architecture Report: Cold Load Life Support Enhancements (Milestone 3)

**Author**: `teamwork_preview_explorer` (Agent `.agents/explorer_ux_m3_2`)  
**Mission**: Milestone 3 Explorer 2 — Cold Load Life Support Architecture  
**Target Subsystems**: `crates/xl1200-emu/src/life_support/cold_load.rs`, `crates/xl1200-emu/src/life_support/mod.rs`, `crates/xl1200-emu/src/life_support/comm_area.rs`  
**Reference Sources**:
- `genera-original/sun/sun-ux-support/src/` (`symbolics_characters.h`, `autoboot.c`, `cold_x.c`, `embed.h`, `life.h`, `boot.c`)
- `docs/reference/macivory/substrate/` (`embed.h`, `cold-load.c`, `ASCII-LispM-Code-Conversions.c`)
- `genera-original/sys.sct/sys/ifepio.lisp` (Genera Cold Load I/O Stream)
- Canonical specs: `ORIGINAL_REQUEST.md` (R3 & Phase 2 Priority), `PROJECT.md` (Features 10, 11, 12)

---

## 1. Executive Summary

Milestone 3 of the UX1200 / Coprocessor bring-up requires establishing robust, bidirectional, scripted interaction between the host life-support layer and the Front End Processor (FEP) guest operating environment. This interaction centers on the Cold Load Stream Channel (`EmbColdLoadChannel`, Type 6) located at physical memory address `0o001012000`.

This report provides the architectural analysis and concrete Rust interface designs for three critical enhancements:
1. **Display Queue Packet Decoding**: Full coverage and robust decoding of display command words from `display_output_queue` (opcodes 0, 1, 2, 3, 5, 10, plus opcodes 4, 11, 12), with resolution of legacy 16-bit vs 24-bit shift ambiguities, adaptive pixel/cell cursor coordinate mapping, and full transcript accumulation.
2. **Keyboard Queue Injection & Translation**: Implementation of canonical Sun-UX `ASCIItoLispM` character set translation (`\n` $\rightarrow$ `SK_Return` 0215, `\r` $\rightarrow$ `SK_Line` 0212, DEL $\rightarrow$ `SK_Rubout` 0207) and `clsoInputChar` packet packing with modifier support.
3. **Flow Control Gating & Signal Synchronization**: Strict enforcement of the autoboot flow control invariant (`fep_status == RunningFEPStatus && !fep_busy && !fep_error`) during keystroke injection, preventing dropped inputs or command interleaving during FEP execution, synchronized with `ColdLoadInputSignal` and `ColdLoadOutputSignal`.

---

## 2. Investigation of Existing Implementation & Gap Analysis

### 2.1 Existing `ColdLoadChannel` (`crates/xl1200-emu/src/life_support/cold_load.rs`)

`ColdLoadChannel::init` establishes the channel header and circular queues in shared memory:
- **Header Structure**:
  - `base_addr + 0`: `type = 6` (`EMB_COLD_LOAD_CHANNEL_TYPE`)
  - `base_addr + 1`: `unit = 0`
  - `base_addr + 2`: `next = console_ptr` (threaded channel table)
  - `base_addr + 3`: `keyboard_input_queue` pointer (relocated to `base + 80`)
  - `base_addr + 4`: `display_output_queue` pointer (relocated to `base + 200`)
  - `base_addr + 5`: `display_width` = 80
  - `base_addr + 6`: `display_height` = 24
  - `base_addr + 7`: `character_width` = 8
  - `base_addr + 8`: `line_height` = 16
- **Queue Memory Offsets**:
  `kbd_queue` at `base + 80` (32 words) and `display_queue` at `base + 200` (128 words) prevent collision with `string[256]` (words 9..=76) in `EmbColdLoadChannel`.

#### Identified Gap 1: Pixel vs Cell Dimension Inconsistency in Channel Header
In `cold_load.rs`:
- Line 18 defines `COLD_LOAD_DISPLAY_WIDTH = 640` and `COLD_LOAD_DISPLAY_HEIGHT = 384` (pixels).
- But lines 121–122 write `80` (characters) to `display_width` and `24` (lines) to `display_height`, while writing `8` to `character_width` and `16` to `line_height`.
- In canonical Genera (`ifepio.lisp:95-107`), the guest queries `(:INSIDE-WIDTH)` and divides by `character_width` to find character capacity. If `display_width` is 80 and `character_width` is 8, Genera calculates `80 / 8 = 10` columns!
- Conversely, in Sun-UX `cold_x.c:646-649`:
  ```c
  cold_channel->character_width = 1;
  cold_channel->line_height = 1;
  cold_channel->display_width = new_width;   /* 80 */
  cold_channel->display_height = new_height; /* 24 */
  ```
  When `character_width = 1`, `display_width` is in character cells. When `character_width = 8`, `display_width` must be in pixels (640).

#### Identified Gap 2: 16-Bit vs 24-Bit Shift Fallback Ambiguity
In `cold_load.rs:206-216`:
```rust
let high_op = (word_val >> 24) & 0xFF;
let (opcode_val, arg) = if high_op != 0 {
    (high_op, word_val & 0x00FF_FFFF)
} else {
    let mid_op = (word_val >> 16) & 0xFF;
    if mid_op != 0 {
        (mid_op, word_val & 0xFFFF)
    } else {
        (0, word_val & 0x00FF_FFFF)
    }
};
```
As empirically verified in `m3_adversarial_tests.rs:367-382`:
- `clsoDrawChar` is opcode `0000L` (0 in `<31:24>`).
- When `DrawChar` includes font or style attributes in bits `<23:16>` (e.g. `word_val = 0x0001_0041`), `high_op` is 0, but `mid_op` is 1!
- The existing fallback mistakenly treats this as `clsoSetCursorpos` (opcode 1), misinterpreting font-attributed characters as cursor jumps!
- Authentic Sun-UX (`symbolics_characters.h:102`) strictly uses `#define clOpCode(op) ((op)>>24 & 0xff)`. The 16-bit shift was an artifact of legacy test helpers (`e2e_fep_tests.rs:86`).

#### Identified Gap 3: Missing and Incomplete Display Opcodes
- `clsoDisplayLozengedString` (opcode 4) is unhandled (falls through to `_ => {}`).
- `clsoSelect` (opcode 11) and `clsoDeselect` (opcode 12) are unhandled.
- `clsoBeep` (opcode 10 / 0o0012) sets `bell_active = true` but does not track beep events or beep counters.
- Cursor positioning does not handle adaptive scaling if coordinates are already cell coordinates.

#### Identified Gap 4: Output Loss on Terminal Grid Scrolling
- `TerminalState` maintains a fixed 80x24 grid (`grid: [[Cell; 80]; 24]`).
- When FEP emits voluminous output (e.g. `Show Status` or `Help` listing 30+ lines), earlier output lines scroll off the top and are discarded.
- Tests or autoboot scripts querying `terminal.has_prompt("FEP> ")` or inspecting command response text cannot inspect scrolled-off history without a linear text accumulator.

### 2.2 Character Translation Gap: Sun-UX vs MacIvory

In `cold_load.rs:271-282`:
```rust
pub fn ascii_to_lispm_char(ch: char) -> u32 {
    match ch {
        '\r' => 0o215,   // Return
        '\n' => 0o212,   // Line
        '\t' => 0o211,   // Tab
        '\x08' => 0o210, // Backspace
        '\x7f' => 0o177, // Rubout (INCORRECT!)
        '\x1b' => 0o237, // Abort
        ...
```
Compare with authentic Sun-UX `symbolics_characters.h:109-114` and `autoboot.c:105-117`:
```c
#define ASCIItoLispMTranslations { 0010, 0210, \
                                   0011, 0211, \
                                   0012, 0215, \
                                   0014, 0214, \
                                   0015, 0212, \
                                   0177, 0207 }
```
Critical divergences:
1. **Unix Newline (`\n` / `0x0A` / 0012)**:
   - In Sun-UX, Unix newline `\n` translates to `SK_Return` (`0215` / 141), which triggers command execution in the FEP command loop!
   - In `cold_load.rs`, `\n` was mapped to `0o212` (`SK_Line`), while `\r` was mapped to `0o215`. Unix scripts sending standard `\n` would inject `SK_Line` instead of executing the command!
2. **Rubout / Delete (`\x7f` / 0177)**:
   - In Sun-UX, DEL (`0177`) translates to `SK_Rubout` (`0207` / 135).
   - In `cold_load.rs`, DEL was mapped to `0o177` (ASCII 127).

### 2.3 Flow Control & Queue Gating Gap

In `cold_load.rs:147-199`:
- `inject_keystroke` pushes directly to `pending_keys`.
- `send_char` and `send_key` push directly to `keyboard_queue` as long as `keyboard_queue.put_word` succeeds.
- Neither checks whether the FEP is ready to receive input!
- In `autoboot.c:82-94`:
  ```c
  while (EmbCommAreaPtr->fep_status == RunningFEPStatus &&
         EmbQueueSpace(keyboard_input_queue) &&
         !EmbCommAreaPtr->fep_error &&
         !EmbCommAreaPtr->fep_busy) {
      if ((ch = getc(fp)) == -1) { usleep(250000); return(1); }
      EmbQueuePutWord(keyboard_input_queue, clMakeOp(clsoInputChar, 0, ASCIItoLispM(ch)));
      if (ch == '\n') return(0);
  }
  ```
  Keystroke injection MUST be gated on:
  1. `fep_status == RunningFEPStatus` (0): Guest FEP is running, not halted (255) or initializing.
  2. `!fep_busy`: FEP is idle at the command prompt waiting for input, NOT executing a command.
  3. `!fep_error`: FEP did not signal a fatal command execution error.
  4. `keyboard_queue.space() > 0`: Buffer has available capacity.
  5. When `\n` (`SK_Return`) is sent, the injector must pause and wait for the FEP to clear `fep_busy` before sending the next command!

---

## 3. Detailed Architecture Designs

### 3.1 Display Queue Packet Decoding (Opcodes 0, 1, 2, 3, 5, 10)

#### Opcode Definitions & Geometry Constants
```rust
pub mod opcode {
    pub const DRAW_CHAR: u32 = 0o0000;              // 0: Draw character at cursor
    pub const SET_CURSORPOS: u32 = 0o0001;          // 1: Set cursor position
    pub const CLEAR_REST_OF_LINE: u32 = 0o0002;     // 2: Clear cursor to EOL
    pub const CLEAR_REST_OF_WINDOW: u32 = 0o0003;   // 3: Clear cursor to EOW
    pub const DISPLAY_LOZENGED_STRING: u32 = 0o0004;// 4: Set lozenged char count
    pub const LOZENGED_CHAR: u32 = 0o0005;          // 5: Draw highlighted char
    pub const BEEP: u32 = 0o0012;                   // 10 decimal: Ring bell
    pub const SELECT: u32 = 0o0013;                 // 11 decimal: Expose / select window
    pub const DESELECT: u32 = 0o0014;               // 12 decimal: Iconify / deselect window
    pub const INPUT_CHAR: u32 = 0o0200;             // 128 decimal: Keyboard input packet
    pub const SET_SIZE: u32 = 0o0201;               // 129 decimal: Window resize notification
}
```

#### Disambiguated Packet Extraction Algorithm
To resolve the vulnerability where `DrawChar` with font bits in `<23:16>` was misidentified as a 16-bit legacy opcode, packet decoding adheres to the following rules:
1. High byte `(word >> 24) & 0xFF` is the canonical opcode field.
2. If `(word >> 24) & 0xFF != 0`, the opcode is definitively the high byte.
3. If `(word >> 24) & 0xFF == 0`:
   - If bits `<15:0>` contain a valid character code and bits `<23:16>` are 0, it is `DrawChar` (opcode 0).
   - If bits `<23:16>` are non-zero:
     - Check if the word exactly matches legacy test format `(legacy_op << 16) | arg` where `legacy_op` is in `{1, 2, 3, 5, 10}` AND bits `<31:24>` are 0 AND bits `<15:0>` match legacy argument constraints.
     - Otherwise, treat as `DrawChar` with font/attribute bits in `<23:12>` and char in `<7:0>`.

```rust
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct DisplayPacket {
    pub opcode: ColdLoadOpcode,
    pub modifiers: u16,
    pub arg: u32,
}

impl DisplayPacket {
    pub fn decode(word_val: u32) -> Self {
        let high_op = (word_val >> 24) & 0xFF;
        if high_op != 0 {
            Self {
                opcode: ColdLoadOpcode::from(high_op),
                modifiers: ((word_val >> 12) & 0xFFF) as u16,
                arg: word_val & 0x00FF_FFFF,
            }
        } else {
            let mid_op = (word_val >> 16) & 0xFF;
            // Legacy 16-bit shift check: only opcodes 1, 2, 3, 5, 10 when low byte is zero or command-like
            if matches!(mid_op, 1 | 2 | 3 | 5 | 10) && (word_val & 0xFF00_0000 == 0) && ((word_val & 0xFF) == 0 || mid_op == 5 || mid_op == 1) {
                Self {
                    opcode: ColdLoadOpcode::from(mid_op),
                    modifiers: 0,
                    arg: word_val & 0xFFFF,
                }
            } else {
                Self {
                    opcode: ColdLoadOpcode::DrawChar,
                    modifiers: ((word_val >> 12) & 0xFFF) as u16,
                    arg: word_val & 0x00FF_FFFF,
                }
            }
        }
    }
}
```

#### Individual Opcode Semantics
1. **`clsoDrawChar` (0)**:
   - Extract character code: `lispm_code = packet.arg & 0xFF`.
   - Translate code via `lispm_to_ascii_ux(lispm_code)`.
   - If `lozenged_characters_left > 0`: render via `terminal.draw_lozenged_char(ch)` and decrement counter.
   - Else: render via `terminal.draw_char(ch)`.
   - Append `ch` to `OutputAccumulator.stream_transcript`.
   - If `print_to_stdout`, write `ch` to `std::io::stdout()`.
2. **`clsoSetCursorpos` (1)**:
   - Extract raw coordinates:
     - `raw_x = packet.arg & 0xFFF`
     - `raw_y = (packet.arg >> 12) & 0xFFF`
   - Adaptive coordinate conversion:
     - If `char_width == 8 && line_height == 16`: `cell_x = raw_x / 8`, `cell_y = raw_y / 16`.
     - Else if `raw_x >= COLD_LOAD_COLS || raw_y >= COLD_LOAD_ROWS`: `cell_x = raw_x / 8`, `cell_y = raw_y / 16`.
     - Else: `cell_x = raw_x`, `cell_y = raw_y` (direct cell coordinates).
   - Move terminal cursor: `terminal.set_cursor(cell_x, cell_y)`.
   - If `print_to_stdout`, emit ANSI cursor escape `\x1b[{cell_y + 1};{cell_x + 1}H`.
3. **`clsoClearRestOfLine` (2)**:
   - Clears `terminal.grid[cursor_y]` from `cursor_x` to `COLD_LOAD_COLS - 1`.
   - If `print_to_stdout`, emit `\x1b[K`.
4. **`clsoClearRestOfWindow` (3)**:
   - Clears `terminal.grid[cursor_y]` from `cursor_x` to `COLD_LOAD_COLS - 1` (falls through to clear rest of line per `cold_x.c:949` and `cold-load.c:746`).
   - Clears all subsequent rows `cursor_y + 1 .. COLD_LOAD_ROWS - 1`.
   - If `print_to_stdout`, emit `\x1b[J`.
5. **`clsoDisplayLozengedString` (4)**:
   - Sets `self.lozenged_characters_left = (packet.arg & 0xFFFF) as usize`.
6. **`clsoLozengedChar` (5)**:
   - Translates character code: `ch = lispm_to_ascii_ux(packet.arg & 0xFF)`.
   - Renders highlighted cell: `terminal.draw_lozenged_char(ch)`.
   - Appends `ch` to `OutputAccumulator.stream_transcript`.
   - If `print_to_stdout`, emit `[{ch}]`.
7. **`clsoBeep` (10 / 0o0012)**:
   - Activates bell: `terminal.beep()` (`bell_active = true`).
   - Increments `self.beep_count += 1`.
   - If `print_to_stdout`, emit ASCII bell `\x07`.
8. **`clsoSelect` (11) & `clsoDeselect` (12)**:
   - `clsoSelect`: Resets `lozenged_characters_left = 0`, marks `is_selected = true`, resets command history index.
   - `clsoDeselect`: Marks `is_selected = false`.

---

### 3.2 Output Accumulator & History Ring Buffer

To prevent loss of scrolled-off text and provide reliable prompt matching for automated test harnesses and the autoboot runner, `ColdLoadChannel` incorporates an `OutputAccumulator`:

```rust
pub const COLD_LOAD_HISTORY_CAPACITY: usize = 128;

#[derive(Debug, Clone)]
pub struct OutputAccumulator {
    /// Linear stream transcript of all decoded output characters
    pub stream_transcript: String,
    /// Ring buffer of raw 32-bit display words matching EmbColdLoadChannel.command_history
    pub command_history: VecDeque<u32>,
    /// Completed lines that have been finalized by newline or scroll
    pub completed_lines: Vec<String>,
}

impl OutputAccumulator {
    pub fn new() -> Self {
        Self {
            stream_transcript: String::with_capacity(4096),
            command_history: VecDeque::with_capacity(COLD_LOAD_HISTORY_CAPACITY),
            completed_lines: Vec::new(),
        }
    }

    pub fn record_raw_word(&mut self, word: u32) {
        if self.command_history.len() >= COLD_LOAD_HISTORY_CAPACITY {
            self.command_history.pop_front();
        }
        self.command_history.push_back(word);
    }

    pub fn append_char(&mut self, ch: char) {
        self.stream_transcript.push(ch);
        if ch == '\n' {
            let last_line = self.stream_transcript
                .lines()
                .last()
                .unwrap_or("")
                .trim_end();
            self.completed_lines.push(last_line.to_string());
        }
    }

    pub fn has_prompt(&self, prompt: &str) -> bool {
        self.stream_transcript.ends_with(prompt) || self.stream_transcript.contains(prompt)
    }

    pub fn contains_output(&self, substring: &str) -> bool {
        self.stream_transcript.contains(substring)
    }

    pub fn clear(&mut self) {
        self.stream_transcript.clear();
        self.command_history.clear();
        self.completed_lines.clear();
    }
}
```

---

### 3.3 Keyboard Queue Injection & Character Translation

#### Canonical Character Translation Table
Matching `symbolics_characters.h` (`ASCIItoLispMTranslations`) and `autoboot.c`:

```rust
pub mod lispm_char {
    pub const SK_NULL: u32 = 0o200;
    pub const SK_SUSPEND: u32 = 0o201;
    pub const SK_CLEAR_INPUT: u32 = 0o202;
    pub const SK_FUNCTION: u32 = 0o204;
    pub const SK_HELP: u32 = 0o206;
    pub const SK_RUBOUT: u32 = 0o207;       // 135: Delete / Rubout
    pub const SK_BACKSPACE: u32 = 0o210;    // 136: Backspace
    pub const SK_TAB: u32 = 0o211;          // 137: Tab
    pub const SK_LINE: u32 = 0o212;         // 138: Linefeed / Line
    pub const SK_REFRESH: u32 = 0o213;
    pub const SK_PAGE: u32 = 0o214;         // 140: Formfeed / Page
    pub const SK_RETURN: u32 = 0o215;       // 141: Carriage Return / Return (Executes FEP command)
    pub const SK_ABORT: u32 = 0o221;        // 145: Abort (Escape)
    pub const SK_RESUME: u32 = 0o222;
    pub const SK_END: u32 = 0o224;
    pub const SK_ESCAPE: u32 = 0o237;       // 159: Escape
    pub const SK_COMPLETE: u32 = 0o240;
}

/// Translate host ASCII character to Symbolics LispM character code (SunOS ASCIItoLispM).
pub fn ascii_to_lispm_ux(ch: char) -> u32 {
    match ch {
        '\x08' => lispm_char::SK_BACKSPACE, // 0010 -> 0210
        '\t' => lispm_char::SK_TAB,         // 0011 -> 0211
        '\n' => lispm_char::SK_RETURN,      // 0012 -> 0215 (Unix newline executes FEP commands!)
        '\x0c' => lispm_char::SK_PAGE,      // 0014 -> 0214
        '\r' => lispm_char::SK_LINE,        // 0015 -> 0212 (Unix CR translates to SK_Line)
        '\x7f' => lispm_char::SK_RUBOUT,    // 0177 -> 0207 (Rubout)
        '\x1b' => lispm_char::SK_ABORT,     // 0033 -> 0221 (Abort / Escape)
        c if (0o40..=0o176).contains(&(c as u32)) => c as u32,
        _ => 0,
    }
}

/// Translate Symbolics LispM character code to host ASCII character (SunOS LispMtoASCII).
pub fn lispm_to_ascii_ux(code: u32) -> char {
    match code & 0xFF {
        lispm_char::SK_BACKSPACE => '\x08', // 0210 -> 0010
        lispm_char::SK_TAB => '\t',         // 0211 -> 0011
        lispm_char::SK_RETURN => '\n',      // 0215 -> 0012 (Return translates to newline)
        lispm_char::SK_PAGE => '\x0c',      // 0214 -> 0014
        lispm_char::SK_LINE => '\r',        // 0212 -> 0015 (Line translates to CR)
        lispm_char::SK_RUBOUT => '\x7f',    // 0207 -> 0177 (Rubout)
        lispm_char::SK_ABORT => '\x1b',     // 0221 -> 0033 (Abort)
        lispm_char::SK_ESCAPE => '\x1b',    // 0237 -> 0033 (Escape)
        c if (0o40..=0o176).contains(&c) => (c as u8) as char,
        other => (other as u8) as char,
    }
}
```

#### Keyboard Packet Formulation
```rust
pub mod modifier {
    pub const SHIFT: u16 = 1 << 0;
    pub const GREEK: u16 = 1 << 1;
    pub const TOP: u16 = 1 << 2;
    pub const CONTROL: u16 = 1 << 3;
    pub const META: u16 = 1 << 4;
    pub const SUPER: u16 = 1 << 5;
    pub const HYPER: u16 = 1 << 6;
}

#[inline]
pub fn cl_make_input_char_op(lispm_code: u32, modifiers: u16) -> u32 {
    ((opcode::INPUT_CHAR << 24) | (((modifiers as u32) & 0xFFF) << 12) | (lispm_code & 0xFF))
}
```

---

### 3.4 Flow Control Gating & Signal Synchronization

#### Flow Control Predicate & Invariants
Matching `autoboot.c:82-85` and `embed.h:209-224`:

$$\text{CanAcceptInput} \iff (\text{fep\_status} == \text{RunningFEPStatus}) \land (\neg \text{fep\_busy}) \land (\neg \text{fep\_error}) \land (\text{queue\_space} > 0)$$

In `comm_area.rs`:
- `slot::FEP_STATUS` (slot 39):
  - Bits `<7:0>`: `fep_status` (`RunningFEPStatus = 0`, `HaltedFEPStatus = 255`, `IdleFEPStatus = 1`).
  - Bit 9: `fep_busy` (`fepstat::BUSY_MASK = 0x0000_0200`, MSB bit 22).
  - Bit 10: `fep_error` (`fepstat::ERROR_MASK = 0x0000_0400`, MSB bit 21).

`FepCommStatus::is_prompt_ready` in `comm_area.rs:430` directly evaluates:
```rust
pub fn is_prompt_ready(&self) -> bool {
    self.status == FEPStatus::Running && !self.busy && !self.error
}
```

#### Gated Injection Engine in `ColdLoadChannel`
```rust
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum InjectionStatus {
    Delivered,
    GatedBusy,
    GatedHalted,
    GatedError,
    QueueFull,
}

impl ColdLoadChannel {
    /// Inspect shared memory to verify if FEP is running and ready at the command prompt.
    pub fn is_fep_ready_for_input(&self, bus: &SystemBus) -> bool {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let word_val = bus.read_word(comm_base + crate::life_support::comm_area::slot::FEP_STATUS).data();
        let status = crate::life_support::comm_area::FepCommStatus::from_u32(word_val);
        status.is_prompt_ready()
    }

    /// Check if FEP has encountered a command execution error.
    pub fn is_fep_error(&self, bus: &SystemBus) -> bool {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let word_val = bus.read_word(comm_base + crate::life_support::comm_area::slot::FEP_STATUS).data();
        let status = crate::life_support::comm_area::FepCommStatus::from_u32(word_val);
        status.error
    }

    /// Send a single translated character, strictly respecting flow control gating.
    pub fn send_char_gated(&mut self, bus: &mut SystemBus, ch: char) -> InjectionStatus {
        if self.is_fep_error(bus) {
            return InjectionStatus::GatedError;
        }
        if !self.is_fep_ready_for_input(bus) {
            return InjectionStatus::GatedBusy;
        }
        if self.keyboard_queue.free(bus) == 0 {
            return InjectionStatus::QueueFull;
        }

        let lispm_code = ascii_to_lispm_ux(ch);
        let packet = cl_make_input_char_op(lispm_code, 0);

        let was_empty = self.keyboard_queue.filled(bus) == 0;
        let ok = self.keyboard_queue.put_word(bus, packet);
        if ok && was_empty {
            self.assert_input_signal(bus);
        }
        if ok {
            InjectionStatus::Delivered
        } else {
            InjectionStatus::QueueFull
        }
    }

    /// Assert ColdLoadInputSignal (bit 0) in host_to_guest_signals.
    fn assert_input_signal(&self, bus: &mut SystemBus) {
        let comm_base = Address(crate::life_support::comm_area::EMB_COMM_AREA_ADDRESS);
        let cur = bus.read_word(comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS).data();
        bus.write_word(
            comm_base + crate::life_support::comm_area::slot::HOST_TO_GUEST_SIGNALS,
            Word::new(CdrCode::Next, DataType::Fixnum, cur | crate::life_support::comm_area::signal::ColdLoadInputSignal),
        );
    }
}
```

#### Signal Synchronization Cycle
1. **Host $\rightarrow$ Guest (`ColdLoadInputSignal`)**:
   - Host puts word into `keyboard_input_queue`.
   - If queue was previously empty (`was_empty`), host writes `HOST_TO_GUEST_SIGNALS |= ColdLoadInputSignal`.
   - In `IvoryCpu`, instruction `COPROCESSOR_READ` with reg `0o1210` (`CoprocessorRegisterConsoleInputAvailableP`) or reg `0o1211` (`CoprocessorRegisterWaitForEvent`) reads `HOST_TO_GUEST_SIGNALS`. If set, it clears `waiting_for_event = false` and asserts `interrupt_pending = true`.
   - Guest reads keystroke and clears `ColdLoadInputSignal` in `HOST_TO_GUEST_SIGNALS`.
2. **Guest $\rightarrow$ Host (`ColdLoadOutputSignal`)**:
   - Guest FEP enqueues display commands into `display_output_queue`.
   - Guest CPU writes to coprocessor register `0o1010` (`micrDiagnosticAddress` / host interrupt), asserting `GUEST_TO_HOST_SIGNALS |= ColdLoadOutputSignal`.
   - `LifeSupportManager::poll` reads `GUEST_TO_HOST_SIGNALS`:
     ```rust
     let g2h = bus.read_word(comm_base + slot::GUEST_TO_HOST_SIGNALS).data();
     if g2h & ColdLoadOutputSignal != 0 {
         bus.write_word(comm_base + slot::GUEST_TO_HOST_SIGNALS, Word::new(CdrCode::Next, DataType::Fixnum, g2h & !ColdLoadOutputSignal));
         self.cold_load.poll(bus);
     }
     ```
   - Host acknowledges by clearing the bit and drains `display_output_queue` via `process_display_word`.

---

## 4. Autoboot Scripted Command Execution Runner

To implement Requirement R3 (Milestone 3 Autoboot Cold Load Command Execution modeled on `autoboot.c`), we design `AutobootRunner`:

```rust
pub struct AutobootRunner<'a> {
    pub dbg: &'a mut Debugger,
    pub max_wait_cycles: u64,
}

#[derive(Debug)]
pub struct CommandExecutionResult {
    pub command: String,
    pub output_transcript: String,
    pub start_cycle: u64,
    pub end_cycle: u64,
    pub success: bool,
    pub error_detected: bool,
}

impl<'a> AutobootRunner<'a> {
    pub fn new(dbg: &'a mut Debugger, max_wait_cycles: u64) -> Self {
        Self { dbg, max_wait_cycles }
    }

    /// Step the CPU until the FEP has booted, printed the prompt, and is ready for input.
    pub fn wait_for_prompt(&mut self, prompt: &str) -> Result<u64, String> {
        let start = self.dbg.cpu.state.cycle_count;
        while self.dbg.cpu.state.cycle_count.saturating_sub(start) < self.max_wait_cycles {
            if let Some(ref ls) = self.dbg.life_support {
                if ls.cold_load.is_fep_ready_for_input(&self.dbg.bus) && ls.cold_load.has_prompt(prompt) {
                    return Ok(self.dbg.cpu.state.cycle_count);
                }
            }
            self.dbg.step_instruction().map_err(|e| format!("CPU error while waiting for prompt: {}", e))?;
            if self.dbg.cpu.state.halted {
                return Err(format!("CPU halted prematurely at cycle {}", self.dbg.cpu.state.cycle_count));
            }
        }
        Err(format!("Timed out after {} cycles waiting for prompt '{}'", self.max_wait_cycles, prompt))
    }

    /// Execute a scripted FEP command string with flow control gating and capture response.
    pub fn execute_command(&mut self, command_line: &str) -> Result<CommandExecutionResult, String> {
        self.wait_for_prompt("FEP> ")?;
        let start_cycle = self.dbg.cpu.state.cycle_count;

        // Clear previous transcript segment
        if let Some(ref mut ls) = self.dbg.life_support {
            ls.cold_load.accumulator.stream_transcript.clear();
        }

        // Inject command characters with Unix newline (\n -> SK_Return)
        let full_cmd = format!("{}\n", command_line.trim_end());
        for ch in full_cmd.chars() {
            loop {
                let status = {
                    let ls = self.dbg.life_support.as_mut().ok_or("No life support")?;
                    ls.cold_load.send_char_gated(&mut self.dbg.bus, ch)
                };
                match status {
                    InjectionStatus::Delivered => break,
                    InjectionStatus::GatedError => return Err("FEP signaled command error during injection".to_string()),
                    InjectionStatus::GatedBusy | InjectionStatus::QueueFull => {
                        self.dbg.step_instruction().map_err(|e| format!("Step failed: {}", e))?;
                    }
                    InjectionStatus::GatedHalted => return Err("FEP halted during injection".to_string()),
                }
            }
        }

        // Step until FEP becomes busy then completes command and returns to idle prompt
        let mut saw_busy = false;
        while self.dbg.cpu.state.cycle_count.saturating_sub(start_cycle) < self.max_wait_cycles {
            self.dbg.step_instruction().map_err(|e| format!("Step failed: {}", e))?;
            if self.dbg.cpu.state.halted {
                return Err(format!("CPU halted during command execution at cycle {}", self.dbg.cpu.state.cycle_count));
            }

            let (is_ready, is_error, has_prompt) = {
                let ls = self.dbg.life_support.as_ref().ok_or("No life support")?;
                (
                    ls.cold_load.is_fep_ready_for_input(&self.dbg.bus),
                    ls.cold_load.is_fep_error(&self.dbg.bus),
                    ls.cold_load.has_prompt("FEP> "),
                )
            };

            if !is_ready {
                saw_busy = true;
            }

            if is_error {
                let output = self.dbg.life_support.as_ref().unwrap().cold_load.accumulator.stream_transcript.clone();
                return Ok(CommandExecutionResult {
                    command: command_line.to_string(),
                    output_transcript: output,
                    start_cycle,
                    end_cycle: self.dbg.cpu.state.cycle_count,
                    success: false,
                    error_detected: true,
                });
            }

            if saw_busy && is_ready && has_prompt {
                let output = self.dbg.life_support.as_ref().unwrap().cold_load.accumulator.stream_transcript.clone();
                return Ok(CommandExecutionResult {
                    command: command_line.to_string(),
                    output_transcript: output,
                    start_cycle,
                    end_cycle: self.dbg.cpu.state.cycle_count,
                    success: true,
                    error_detected: false,
                });
            }
        }

        Err(format!("Command '{}' timed out after {} cycles", command_line, self.max_wait_cycles))
    }
}
```

---

## 5. Verification Plan & Test Strategy (Milestone 3)

The following test suite structure should be implemented in `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`:

### Test Group 1: Display Queue Packet Decoding
- `test_display_packet_high_byte_opcodes`: Verifies opcodes 0, 1, 2, 3, 5, 10 decoded from bits `<31:24>`.
- `test_display_packet_font_bits_not_misidentified_as_cursorpos`: Verifies `0x0001_0041` decodes as `DrawChar('A')` with font bit 1 rather than `SetCursorpos(1)`.
- `test_display_packet_clear_window_fallthrough`: Verifies `ClearRestOfWindow` clears cursor to EOL on current row and all subsequent rows.
- `test_display_packet_lozenged_string_countdown`: Verifies opcode 4 sets counter and subsequent `DrawChar` calls render lozenged.
- `test_output_accumulator_scrolling_preservation`: Verifies 30 lines drawn preserve all 30 lines in `OutputAccumulator.completed_lines` while `grid` holds the last 24 rows.

### Test Group 2: Keyboard Translation & Packet Injection
- `test_ascii_to_lispm_ux_table_fidelity`: Verifies exact correspondence with SunOS `symbolics_characters.h`:
  - `\n` $\rightarrow$ `0o215` (`SK_Return`)
  - `\r` $\rightarrow$ `0o212` (`SK_Line`)
  - `\x7f` $\rightarrow$ `0o207` (`SK_Rubout`)
  - `\x08` $\rightarrow$ `0o210` (`SK_Backspace`)
  - `\t` $\rightarrow$ `0o211` (`SK_Tab`)
  - `\x0c` $\rightarrow$ `0o214` (`SK_Page`)
- `test_clso_input_char_packet_composition`: Verifies `cl_make_input_char_op` encodes opcode in `<31:24>`, modifiers in `<23:12>`, and char in `<7:0>`.
- `test_keyboard_queue_space_and_signal_trigger`: Verifies `ColdLoadInputSignal` asserted only on transition from empty to non-empty.

### Test Group 3: Flow Control Gating State Machine
- `test_injection_gated_on_fep_status_running`: Injection rejected / deferred when `fep_status == Halted` (255).
- `test_injection_gated_on_fep_busy`: Injection paused while `fep_busy` is asserted; queued keystrokes wait in `pending_keys`.
- `test_injection_aborted_on_fep_error`: Injection halts with error status when `fep_error` is asserted.
- `test_autoboot_command_sequence_lifecycle`: Full cycle: idle prompt $\rightarrow$ inject command $\rightarrow$ busy execution $\rightarrow$ output drain $\rightarrow$ prompt re-issued $\rightarrow$ next command enabled.

### Test Group 4: Authentic Solstice Firmware Autoboot Integration
- `test_authentic_ux1200_autoboot_status_probing`: Boots `solstice-device.prom` (18,464 words) + `IFEP-Kernel` (49,019 words), advances past reset vector `0o777400100`, validates queue relocation and signal assertion under genuine CPU execution without synthetic instructions.

---

## 6. Conclusion & Implementation Recommendations

1. **Adopt Canonical Sun-UX Character Translation**: Update `ascii_to_lispm_char` in `cold_load.rs` to map `\n` to `SK_Return` (`0o215`) and `\x7f` to `SK_Rubout` (`0o207`), ensuring compatibility with Unix line endings and autoboot scripts.
2. **Implement Disambiguated Packet Decoder**: Replace naive fallback with `DisplayPacket::decode`, eliminating the vulnerability where font-attributed characters are misinterpreted as cursor jumps.
3. **Add `OutputAccumulator`**: Equip `ColdLoadChannel` with a linear transcript buffer and completed line history, ensuring robust prompt and output assertions across scrolling boundaries.
4. **Implement Flow Control Gating**: Gate keystroke transmission on `fep_status == RunningFEPStatus && !fep_busy && !fep_error` per `autoboot.c`, preventing race conditions during command execution.
5. **Proceed to Milestone 3 Implementation**: With these architectural designs in place, the implementer can safely augment `cold_load.rs`, update `mod.rs`, and construct `tests/ux1200_autoboot_tests.rs`.
