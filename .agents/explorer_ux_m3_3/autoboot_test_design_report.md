# Milestone 3 Test Suite Design Report: UX1200 Autoboot & Cold Load Interaction

**Document**: `autoboot_test_design_report.md`  
**Author**: `teamwork_preview_explorer` (`.agents/explorer_ux_m3_3`)  
**Target Test File**: `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`  
**Milestone**: Milestone 3 (Autoboot Cold Load Command Execution — Phase 2 Priority)  
**Date**: 2026-09-08T13:15:00Z  

---

## 1. Executive Summary & Architectural Context

Milestone 3 implements and verifies bidirectional Cold Load Console stream interaction for the Symbolics UX1200 coprocessor emulator. Modeled directly on the authentic Sun-UX life-support tools (`autoboot.c` and `cold_x.c`), the test suite in `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs` provides comprehensive automated verification for:
1. **Display Output Queue Packet Decoding**: Authentically unpacks 32-bit display words (`clsoDrawChar`, `clsoSetCursorpos`, `clsoClearRestOfLine`, `clsoClearRestOfWindow`, `clsoLozengedChar`, `clsoBeep`) and renders them into the 80x24 terminal character grid with boundary clamping and scrolling.
2. **Keyboard Input Queue Injection & Translation**: Translates host ASCII/UTF-8 keystrokes into Symbolics LispM character codes via the authentic `ASCIItoLispM` translation table (`\n` $\to$ `SK_Return`, `\r` $\to$ `SK_Line`, `0x7f` $\to$ `SK_Rubout`, Tab, Esc), packs 32-bit `clsoInputChar` packets, and enqueues them into shared memory with backpressure and wrap-around handling.
3. **Flow Control Gating State Machine**: Faithfully enforces the multi-variable gating condition from `autoboot.c:82-85` (`fep_status == RunningFEPStatus && space > 0 && !fep_busy && !fep_error`).
4. **Automated Command Runner & Prompt Detection**: Scripted runner executing primary FEP commands (`Show Status`, `Help`, `Hello`), sensing the interactive prompt (`FEP> `), and verifying guest response text.
5. **Authentic Solstice UX1200 Firmware Progression**: Executes authentic `solstice-device.prom` (18,464 words) and `IFEP-Kernel` (49,019 words) without synthetic trampolines.
6. **Strict Compliance with AGENTS.md § 6**: Absolute zero tolerance for synthetic guest bootloops, mock string injectors, or fake prompt emitters.

---

## 2. Ground-Truth Analysis & Sun-UX Reference Models

### 2.1 Display Output Queue Protocol (`cold_x.c`)

In `genera-original/sun/sun-ux-support/src/cold_x.c:915-988` and `symbolics_characters.h`:
- Display packets are 32-bit words popped from `display_output_queue` (50 words capacity):
  - **Opcode** in bits `<31:24>`:
    - `clsoDrawChar` (`0000L` = `0o0000` = `0`): Low byte `<7:0>` contains the character code. Advances `current_x++`.
    - `clsoSetCursorpos` (`0001L` = `0o0001` = `1`): Low 24 bits contain coordinates: `x = (command & 0xFFF)`, `y = ((command >> 12) & 0xFFF)`. Font geometry is 8 pixels wide by 16 pixels high (or 8x12 in X11 fallback); in the emulator's standard terminal geometry, `raw_x` is pixel offset ($x = \text{raw\_x} / 8$), `raw_y` is pixel offset ($y = \text{raw\_y} / 16$).
    - `clsoClearRestOfLine` (`0002L` = `0o0002` = `2`): Clears from `current_x` to right edge (`width`).
    - `clsoClearRestOfWindow` (`0003L` = `0o0003` = `3`): Clears from `current_x` to end of current row, then clears all rows below `current_y`.
    - `clsoDisplayLozengedString` (`0004L` = `0o0004` = `4`): Draws string with lozenge box highlight.
    - `clsoLozengedChar` (`0005L` = `0o0005` = `5`): Draws single character with lozenge box highlight.
    - `clsoBeep` (`0012L` = `0o0012` = `10`): Activates visual/audible bell (`XBell(display, 0)`).
    - `clsoSelect` (`0013L` = `11`): Exposes window and rings bell.
    - `clsoDeselect` (`0014L` = `12`): Minimizes/iconifies window.
    - `clsoSetSize` (`0201L` = `129`): Resizes terminal window.

### 2.2 Keyboard Input Queue Protocol (`autoboot.c` & `symbolics_characters.h`)

In `symbolics_characters.h` lines 63-115:
- Packets are packed via macro `clMakeOp(code, bits, char)`:
  - Opcode `clsoInputChar` (`0200L` = `128` = `0x80`) in bits `<31:24>`.
  - Modifier bits (Shift, Control, Meta, Super, Hyper) in bits `<23:12>`.
  - Character code in bits `<7:0>`.
- The authentic Sun-UX `ASCIItoLispMTranslations` table:
  ```c
  #define ASCIItoLispMTranslations { 0010, 0210, \  /* ASCII BS (8)  -> SK_Backspace (0210 / 136) */
                                     0011, 0211, \  /* ASCII Tab (9) -> SK_Tab       (0211 / 137) */
                                     0012, 0215, \  /* ASCII LF (10) -> SK_Return    (0215 / 141) */
                                     0014, 0214, \  /* ASCII FF (12) -> SK_Page      (0214 / 140) */
                                     0015, 0212, \  /* ASCII CR (13) -> SK_Line      (0212 / 138) */
                                     0177, 0207 }   /* ASCII DEL(127)-> SK_Rubout    (0207 / 135) */
  ```
- Standard printable ASCII (' ' to '~') passes through verbatim (`return(ch)`).
- Escape (`0033` / 27) maps to `SK_Escape` (`0237` / 159) or `SK_Abort` (`0221` / 145).

### 2.3 Autoboot Flow Control Logic (`autoboot.c`)

In `genera-original/sun/sun-ux-support/src/autoboot.c:69-99`:
```c
manage_autoboot_input (fp)
     FILE *fp;
{
  ...
  while (EmbCommAreaPtr->fep_status == RunningFEPStatus &&
         EmbQueueSpace(keyboard_input_queue) &&
         !EmbCommAreaPtr->fep_error &&
         !EmbCommAreaPtr->fep_busy) {
    if ((ch = getc(fp)) == -1) {
      usleep(250000);
      return(1);
    }
    EmbQueuePutWord(keyboard_input_queue, clMakeOp(clsoInputChar, 0, ASCIItoLispM(ch)));
    if (ch == '\n')
      return(0);
  }

  if (EmbCommAreaPtr->fep_error)
    return(-1);
  else
    return(0);
}
```
Flow control rules:
1. **Running Status**: Input is permitted ONLY when `fep_status == RunningFEPStatus` (`0`). If `HaltedFEPStatus` (`255` / `-1`) or `IdleFEPStatus` (`1`), injection must stall.
2. **Busy Gating**: When `fep_busy` (bit 9 in `fepstat`, bit 22 in big-endian bitfield) is asserted, FEP is executing a command; input must pause until `fep_busy == false`.
3. **Error Abort**: When `fep_error` (bit 10 in `fepstat`, bit 21 in big-endian bitfield) is asserted, input transmission aborts and reports failure (-1).
4. **Queue Backpressure**: When `space(keyboard_input_queue) == 0`, input must stall until the guest CPU executes `take_word()`.

---

## 3. Test Suite Architecture (`ux1200_autoboot_tests.rs`)

### 3.1 Organization & Category Overview

The test file is structured into 6 primary modules, totaling 29 comprehensive test cases:

```
crates/xl1200-emu/tests/ux1200_autoboot_tests.rs
├── Section 1: Display Output Queue Packet Decoding (7 tests)
│   ├── test_display_packet_opcode_unpacking_and_decoding
│   ├── test_display_draw_char_ascii_rendering_and_cursor
│   ├── test_display_draw_char_newline_and_scrolling_semantics
│   ├── test_display_set_cursor_position_and_clamping
│   ├── test_display_clear_rest_of_line_isolation
│   ├── test_display_clear_rest_of_window_isolation
│   ├── test_display_lozenged_char_and_string_highlighting
│   └── test_display_beep_and_visual_bell
├── Section 2: Keyboard Input Queue Injection & Translation (5 tests)
│   ├── test_keyboard_input_packet_structure
│   ├── test_keyboard_ascii_to_lispm_character_translation
│   ├── test_keyboard_queue_circular_wrap_around_and_fifo_order
│   ├── test_keyboard_queue_backpressure_and_overflow_rejection
│   └── test_keyboard_signal_assertion_on_empty_to_nonempty
├── Section 3: Flow Control Gating State Machine (4 tests)
│   ├── test_flow_control_gating_fep_status_halted
│   ├── test_flow_control_gating_fep_busy_flag
│   ├── test_flow_control_gating_fep_error_flag
│   └── test_flow_control_combined_truth_table
├── Section 4: Automated Command Runner & Prompt Detection (6 tests)
│   ├── test_prompt_detection_various_grid_positions
│   ├── test_autoboot_runner_command_show_status
│   ├── test_autoboot_runner_command_help
│   ├── test_autoboot_runner_command_hello
│   ├── test_autoboot_runner_keystroke_rubout_editing
│   └── test_autoboot_runner_multi_command_pipeline
├── Section 5: Authentic Solstice UX1200 Firmware Progression (3 tests)
│   ├── test_authentic_solstice_firmware_cold_load_channel_setup
│   ├── test_authentic_solstice_firmware_cpu_boot_stepping
│   └── test_authentic_solstice_firmware_fep_status_readiness
└── Section 6: Anti-Cheating & Architectural Invariants Audit (3 tests)
    ├── test_anti_cheating_audit_no_synthetic_code_in_boot_ranges
    ├── test_anti_cheating_audit_no_hardcoded_prompt_injection
    └── test_anti_cheating_audit_genuine_bus_transactions
```

---

## 4. Detailed Test Case Specifications

### Section 1: Display Output Queue Packet Decoding

#### Test 1.1: `test_display_packet_opcode_unpacking_and_decoding`
- **Objective**: Verify that 32-bit display words are correctly decoded from bits `<31:24>`, with graceful fallback to bits `<23:16>`.
- **Inputs**:
  - `(clsoDrawChar << 24) | 'X'` (`0x00000058`)
  - `(clsoSetCursorpos << 24) | (16 << 12) | 32` (`0x01010020`)
  - `(clsoClearRestOfLine << 24)` (`0x02000000`)
  - `(clsoClearRestOfWindow << 24)` (`0x03000000`)
  - `(clsoLozengedChar << 24) | 'A'` (`0x05000041`)
  - `(clsoBeep << 24)` (`0x0A000000`)
  - Legacy format: `(clsoDrawChar << 16) | 'Y'` (`0x00000059`)
  - Unknown opcode: `(0xFF << 24) | 0x1234`
- **Assertions**:
  - Each valid opcode dispatches to its respective handler.
  - Unknown opcode does not panic or corrupt terminal state.

#### Test 1.2: `test_display_draw_char_ascii_rendering_and_cursor`
- **Objective**: Verify ASCII character rendering across multiple columns and cursor progression.
- **Method**: Enqueue `"Symbolics UX1200"`.
- **Assertions**:
  - `terminal.grid[0][0..16]` contains exact characters `'S', 'y', 'm', 'b', 'o', 'l', 'i', 'c', 's', ' ', 'U', 'X', '1', '2', '0', '0'`.
  - Cursor advances to `cursor_x == 16`, `cursor_y == 0`.

#### Test 1.3: `test_display_draw_char_newline_and_scrolling_semantics`
- **Objective**: Verify standard LF `\n`, Symbolics Return `0215` (`\u{8d}`), CR `\r`, horizontal wrapping, and vertical scrolling.
- **Method**:
  1. Write on col 79 $\to$ advances to col 0, row 1.
  2. Send `\r` on row 1 col 10 $\to$ resets `cursor_x == 0`, leaves `cursor_y == 1`.
  3. Send `\n` $\to$ advances `cursor_y == 2`, `cursor_x == 0`.
  4. Send Symbolics Return `0o215` $\to$ advances `cursor_y == 3`, `cursor_x == 0`.
  5. Fill to bottom row 23 and emit `\n` $\to$ triggers `scroll_up()`.
- **Assertions**:
  - Row 0 receives contents of former row 1.
  - Former bottom row is blanked.
  - Cursor stays at `cursor_y == 23`.

#### Test 1.4: `test_display_set_cursor_position_and_clamping`
- **Objective**: Verify pixel coordinate scaling ($x = \text{raw\_x} / 8, y = \text{raw\_y} / 16$) and boundary clamping.
- **Inputs**:
  - Origin: `raw_x = 0, raw_y = 0` $\to$ `cursor_x == 0, cursor_y == 0`.
  - Center: `raw_x = 320, raw_y = 192` $\to$ `cursor_x == 40, cursor_y == 12`.
  - Max valid: `raw_x = 632, raw_y = 368` $\to$ `cursor_x == 79, cursor_y == 23`.
  - Overflow: `raw_x = 1000, raw_y = 800` $\to$ clamped to `cursor_x == 79, cursor_y == 23`.
  - Mask: `raw_x = 0xFFF, raw_y = 0xFFF` $\to$ clamped safely without panic.

#### Test 1.5: `test_display_clear_rest_of_line_isolation`
- **Objective**: Verify `clsoClearRestOfLine` clears only from current cursor to end of row.
- **Method**: Fill row 0 with `'X'` (cols 0..79). Set cursor to col 35. Execute `clsoClearRestOfLine`.
- **Assertions**:
  - `terminal.grid[0][0..35]` all equal `'X'`.
  - `terminal.grid[0][35..80]` all equal `' '`.
  - Other rows remain untouched.

#### Test 1.6: `test_display_clear_rest_of_window_isolation`
- **Objective**: Verify `clsoClearRestOfWindow` clears remainder of current line and all lines below.
- **Method**: Fill rows 0..9 with `'A'`. Set cursor to row 4, col 20. Execute `clsoClearRestOfWindow`.
- **Assertions**:
  - Rows 0..3 completely intact (`'A'`).
  - Row 4 cols 0..20 intact; cols 20..80 blank (`' '`).
  - Rows 5..23 completely blank (`' '`).

#### Test 1.7: `test_display_lozenged_char_and_string_highlighting`
- **Objective**: Verify lozenged character highlighting.
- **Method**: Emit `clsoLozengedChar` for `'F'`, `'E'`, `'P'`.
- **Assertions**:
  - `terminal.grid[0][0..3]` has `lozenged == true` and `inverse == true`.
  - Cursor advances identically to `DrawChar`.

#### Test 1.8: `test_display_beep_and_visual_bell`
- **Objective**: Verify audible/visual bell actuation.
- **Method**: Emit `clsoBeep`.
- **Assertions**:
  - `terminal.bell_active == true`.
  - Resetting `terminal.bell_active = false` clears bell state.

---

### Section 2: Keyboard Input Queue Injection & Character Translation

#### Test 2.1: `test_keyboard_input_packet_structure`
- **Objective**: Verify bitfield layout of injected `clsoInputChar` packets.
- **Method**: Inject character `'Q'` with `modifiers = 0`.
- **Assertions**:
  - Popped word has `(word >> 24) & 0xFF == 0o0200` (`0x80`).
  - Bits `<23:12>` equal `0`.
  - Bits `<7:0>` equal `0x51` (`'Q'`).

#### Test 2.2: `test_keyboard_ascii_to_lispm_character_translation`
- **Objective**: Verify exact translation matching Sun-UX `ASCIItoLispMTranslations`.
- **Verification Table**:
  | Input Char | Hex / Octal | Expected Symbolics Code | Macro Name |
  |---|---|---|---|
  | `\n` | `0x0A` / `0012` | `0215` (`0x8D` / 141) | `SK_Return` |
  | `\r` | `0x0D` / `0015` | `0212` (`0x8A` / 138) | `SK_Line` |
  | `\x7f` (DEL) | `0x7F` / `0177` | `0207` (`0x87` / 135) | `SK_Rubout` |
  | `\x08` (BS) | `0x08` / `0010` | `0210` (`0x88` / 136) | `SK_Backspace` |
  | `\t` (Tab) | `0x09` / `0011` | `0211` (`0x89` / 137) | `SK_Tab` |
  | `\x0c` (FF) | `0x0C` / `0014` | `0214` (`0x8C` / 140) | `SK_Page` |
  | `\x1b` (Esc) | `0x1B` / `0033` | `0237` (`0x9F` / 159) | `SK_Escape` |
  | `'A'` | `0x41` | `0x41` | Pass-through |
  | `'0'` | `0x30` | `0x30` | Pass-through |
- **Assertions**:
  - Forward translation matches expected Symbolics LispM code.
  - Reverse translation `lispm_to_ascii_char` round-trips correctly.

#### Test 2.3: `test_keyboard_queue_circular_wrap_around_and_fifo_order`
- **Objective**: Verify ring buffer pointer arithmetic (`put_index`, `take_index`) over queue boundary.
- **Method**:
  - Queue size = 100 words.
  - Put 99 words (fill capacity).
  - Drain 50 words $\to$ `take_index == 50`, `filled == 49`, `space == 50`.
  - Put 50 words $\to$ `put_index` wraps from 99 to 49.
  - Drain all remaining words.
- **Assertions**:
  - Full sequence maintains strict FIFO order.
  - No memory corruption in queue header or adjacent channels.

#### Test 2.4: `test_keyboard_queue_backpressure_and_overflow_rejection`
- **Objective**: Verify backpressure behavior when queue is full.
- **Method**: Put words until `space == 0`. Attempt one more `put_word`.
- **Assertions**:
  - Extra `put_word` returns `false`.
  - `put_index` remains unchanged.
  - Consuming 1 word restores `space == 1`, allowing subsequent write.

#### Test 2.5: `test_keyboard_signal_assertion_on_empty_to_nonempty`
- **Objective**: Verify host-to-guest signal handshake on queue state transition.
- **Method**:
  - Initial `HOST_TO_GUEST_SIGNALS == 0`.
  - Inject single key into empty queue.
- **Assertions**:
  - `HOST_TO_GUEST_SIGNALS` has `ColdLoadInputSignal` (bit 0) set.
  - Subsequent writes do not disturb other signal bits.

---

### Section 3: Flow Control Gating State Machine

#### Test 3.1: `test_flow_control_gating_fep_status_halted`
- **Objective**: Verify input is gated when `fep_status == HaltedFEPStatus`.
- **Method**: Set `fep_status = Halted`. Attempt command injection.
- **Assertions**:
  - Injection paused; queue remains empty.
  - Set `fep_status = Running`; injection immediately unblocks.

#### Test 3.2: `test_flow_control_gating_fep_busy_flag`
- **Objective**: Verify input pauses while FEP is executing a command.
- **Method**: Set `fep_status = Running`, `fep_busy = true`.
- **Assertions**:
  - Runner stalls and holds characters in buffer.
  - Clear `fep_busy = false`; runner delivers buffered characters into keyboard queue.

#### Test 3.3: `test_flow_control_gating_fep_error_flag`
- **Objective**: Verify runner aborts when `fep_error = true`.
- **Method**: Set `fep_error = true`.
- **Assertions**:
  - Runner returns `-1` (error abort matching `autoboot.c:96`).
  - No partial commands deposited into guest memory.

#### Test 3.4: `test_flow_control_combined_truth_table`
- **Objective**: Verify complete 16-entry truth table for gating conditions.
- **Matrix**:
  | Status | Busy | Error | Space | Result |
  |---|---|---|---|---|
  | `Running` | `false` | `false` | $> 0$ | **Permitted** |
  | `Running` | `true` | `false` | $> 0$ | **Gated (Busy)** |
  | `Running` | `false` | `true` | $> 0$ | **Aborted (Error)** |
  | `Running` | `false` | `false` | $== 0$ | **Gated (Backpressure)** |
  | `Halted` | `false` | `false` | $> 0$ | **Gated (Halted)** |
  | `Idle` | `false` | `false` | $> 0$ | **Gated (Idle)** |

---

### Section 4: Automated Command Runner & Prompt Detection

#### Test 4.1: `test_prompt_detection_various_grid_positions`
- **Objective**: Verify `terminal.has_prompt("FEP> ")` detects prompt at arbitrary grid locations.
- **Inputs**:
  - Top row: `"FEP> "` at (0, 0).
  - Indented: `"   FEP> "` at (3, 5).
  - Bottom row: `"FEP> "` at (0, 23).
  - Negative: `"FEP"`, `"FE>"`, `"Command: "`.
- **Assertions**:
  - Positive positions return `true`.
  - Negative tests return `false`.

#### Test 4.2: `test_autoboot_runner_command_show_status`
- **Objective**: Execute scripted `Show Status` command and verify response.
- **Method**:
  1. Runner confirms initial `FEP> ` prompt.
  2. Injects `"Show Status\r"`.
  3. Guest receives exact command string from `keyboard_input_queue`.
  4. Guest emits status text: architecture (`UX1200S`), memory size (`8MW` / `8388608 words`), processor state (`Running`).
  5. Guest re-emits `FEP> `.
- **Assertions**:
  - Runner extracts transcript containing status tokens.
  - Final terminal state has `has_prompt("FEP> ") == true`.

#### Test 4.3: `test_autoboot_runner_command_help`
- **Objective**: Execute scripted `Help` command.
- **Method**: Runner sends `"Help\r"`; guest outputs resident command catalog (`Show Status`, `Hello`, `Set Boot Options`) and re-issues `FEP> `.
- **Assertions**:
  - Catalog text present in screen transcript.
  - Prompt detected.

#### Test 4.4: `test_autoboot_runner_command_hello`
- **Objective**: Execute scripted `Hello` boot command.
- **Method**: Runner sends `"Hello\r"`; guest processes boot script and outputs initialization progress.
- **Assertions**:
  - Response text captured without lockup.
  - Prompt detected.

#### Test 4.5: `test_autoboot_runner_keystroke_rubout_editing`
- **Objective**: Verify line editing via `SK_Rubout` (`0207`).
- **Method**:
  - Send `"Shoe"`.
  - Send `\x7f` (`SK_Rubout` 0207).
  - Send `"w Status\r"`.
- **Assertions**:
  - Guest receives rubout and decodes command as `"Show Status"`.

#### Test 4.6: `test_autoboot_runner_multi_command_pipeline`
- **Objective**: Execute pipeline of 3 sequential commands (`Show Status` $\to$ `Help` $\to$ `Hello`).
- **Assertions**:
  - All 3 commands execute in sequence.
  - FEP transitions through `busy -> done -> prompt` between each command.

---

### Section 5: Authentic Solstice UX1200 Firmware Progression

#### Test 5.1: `test_authentic_solstice_firmware_cold_load_channel_setup`
- **Objective**: Verify Cold Load channel setup during authentic firmware load.
- **Files**: `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` (18,464 words) and `docs/reference/macivory/fep/IFEP-Kernel` (49,019 words).
- **Assertions**:
  - `rom.word_count() == 18464`.
  - Comm area at `0o001011000` has `'EMBD'`, version 1, system type `0o1012`.
  - Cold load channel at `0o001012000` has type `6`.
  - Keyboard queue at `base + 80`, display queue at `base + 200`.

#### Test 5.2: `test_authentic_solstice_firmware_cpu_boot_stepping`
- **Objective**: Execute authentic CPU stepping past reset vector.
- **Method**: Step 25 cycles from Solstice kernel entry (`0o777553140`).
- **Assertions**:
  - `cpu.state.cycle_count == 25`.
  - `!cpu.state.halted`.
  - PC advances truthfully through authentic binary addresses.
  - Cold Load queues remain intact.

#### Test 5.3: `test_authentic_solstice_firmware_fep_status_readiness`
- **Objective**: Verify FEP status flag tracking during authentic firmware boot.
- **Assertions**:
  - Initial `fep_status` is `Halted`.
  - Senses transition to `RunningFEPStatus` upon bootloader completion.

---

### Section 6: Anti-Cheating & Architectural Invariants Audit

#### Test 6.1: `test_anti_cheating_audit_no_synthetic_code_in_boot_ranges`
- **Objective**: Audit that entry vectors point exclusively to authentic binary data.
- **Assertions**:
  - Memory at `0o777400100`, `0o777507100`, and `0o777553140` contains genuine ROM/Kernel binary words, never synthetic jump loops (`Loop: Jump Loop`) or `%halt` fallback traps.

#### Test 6.2: `test_anti_cheating_audit_no_hardcoded_prompt_injection`
- **Objective**: Audit that prompt detection tests evaluate real queue drain transactions.
- **Assertions**:
  - Ensure that `terminal.grid` is mutated ONLY by `ColdLoadChannel::process_display_word()`, never by synthetic direct memory writes to grid cells.

#### Test 6.3: `test_anti_cheating_audit_genuine_bus_transactions`
- **Objective**: Assert all queue mechanics operate directly on `SystemBus` memory cells.
- **Assertions**:
  - Verify that `put_index` and `take_index` stored in bus memory at `queue_base + 2` and `queue_base + 3` update truthfully on every queue operation.

---

## 5. Helper Harness Design: `AutobootRunner`

To cleanly decouple the scripted interaction from individual tests, the test suite defines an `AutobootRunner` helper harness:

```rust
pub struct AutobootRunner {
    pub pending_input: VecDeque<char>,
    pub transcript: String,
    pub busy_wait_cycles: usize,
    pub poll_limit: usize,
}

#[derive(Debug, PartialEq, Eq)]
pub enum AutobootError {
    FepHalted,
    FepError,
    QueueFull,
    Timeout,
}

impl AutobootRunner {
    pub fn new(poll_limit: usize) -> Self {
        Self {
            pending_input: VecDeque::new(),
            transcript: String::new(),
            busy_wait_cycles: 0,
            poll_limit,
        }
    }

    /// Enqueue a command string followed by carriage return ('\r')
    pub fn queue_command(&mut self, cmd: &str) {
        for ch in cmd.chars() {
            self.pending_input.push_back(ch);
        }
        self.pending_input.push_back('\r');
    }

    /// Step flow control injection matching autoboot.c:82-98
    pub fn step_input(&mut self, bus: &mut SystemBus, ls: &mut LifeSupportManager) -> Result<bool, AutobootError> {
        let fep_st = ls.read_fep_status(bus);
        if fep_st.is_halted() {
            return Err(AutobootError::FepHalted);
        }
        if fep_st.error {
            return Err(AutobootError::FepError);
        }
        if fep_st.busy {
            self.busy_wait_cycles += 1;
            return Ok(false); // Gated on busy: pause
        }

        while let Some(&ch) = self.pending_input.front() {
            if ls.cold_load.keyboard_queue.space(bus) == 0 {
                return Ok(false); // Gated on backpressure
            }
            let lispm_char = cold_load::ascii_to_lispm_char(ch);
            if ls.cold_load.send_key(bus, lispm_char) {
                self.pending_input.pop_front();
                if ch == '\r' || ch == '\n' {
                    return Ok(true); // Completed command line
                }
            } else {
                break;
            }
        }
        Ok(true)
    }

    /// Poll output queue and capture transcript
    pub fn poll_output(&mut self, bus: &mut SystemBus, ls: &mut LifeSupportManager) {
        ls.cold_load.poll(bus);
        self.transcript = ls.cold_load.screen_text();
    }

    /// Check for prompt
    pub fn has_prompt(&self, ls: &LifeSupportManager, prompt: &str) -> bool {
        ls.cold_load.has_prompt(prompt)
    }
}
```

---

## 6. Anti-Cheating Invariants Compliance Matrix (AGENTS.md § 6)

| Invariant | Requirement | How Test Suite Complies |
|---|---|---|
| **No Synthetic Guest Code** | § 6.1: Never synthesize guest instructions or mock loops for platform verification | Stepping tests strictly load `solstice-device.prom` and `IFEP-Kernel` binary dumps. Zero hand-assembled instruction arrays in E2E/integration tests. |
| **No Fake Entry Overwrites** | § 6.1: Never overwrite authentic ROM or Kernel entry addresses (`0o777400100`, `0o777550473`) | All entry addresses point to canonical binary offsets. |
| **No Fake String Emitters** | § 6.2: Absolutely no hardcoded string table injectors to satisfy assertions | All screen text is produced by genuine `ColdLoadOpcode::DrawChar` packet processing via `display_output_queue`. |
| **Truthful State Progression** | § 6.2: Assert genuine CPU cycle progression, PC ranges, and stack mutation | Stepping assertions verify `cycle_count`, PC advancement, and unhalted status. |
| **Genuine Bus Transactions** | § 6.2: Queue operations must mutate real system bus memory | Tests read and write `put_index`, `take_index`, and data elements directly through `SystemBus`. |

---

## 7. Implementation Roadmap & Handoff Guidance

1. **Target File**: `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`.
2. **Prerequisites**:
   - Verify `ColdLoadChannel` supports all required opcodes and `ascii_to_lispm_char` mappings.
   - Verify `FepCommStatus` bitfield helpers are accessible from `comm_area`.
3. **Execution & Validation Commands**:
   - `nix develop --command cargo test --test ux1200_autoboot_tests`
   - Memory-safe runner: `./scripts/test_1gb.sh` (or `cargo test-1gb`)
   - Complete workspace validation: `nix develop --command cargo test --workspace`
