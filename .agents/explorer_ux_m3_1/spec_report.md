# Authoritative Specification Mining Report: Sun-UX Cold Load Stream Protocol, Character Translations, and Autoboot Flow Control

**Date**: 2026-09-08T13:14:30Z  
**Author**: `teamwork_preview_spec_miner` (`.agents/explorer_ux_m3_1`)  
**Assignment**: Milestone 3 Explorer 1 (Cold Load Protocol & Spec Mining)  
**Authoritative Sources**:
- `genera-original/sun/sun-ux-support/src/symbolics_characters.h`
- `genera-original/sun/sun-ux-support/src/autoboot.c`
- `genera-original/sun/sun-ux-support/src/cold_x.c`
- `genera-original/sun/sun-ux-support/src/life.h`
- `genera-original/sun/sun-ux-support/src/embed.h`
- `genera-original/sun/sun-ux-support/src/genera.c`
- `genera-original/sun/sun-ux-support/src/map.c`
- `genera-original/sys.sct/sys/cold-load-stream.lisp`
- `genera-original/sys.sct/sys/ifepio.lisp`
- `genera-original/sys.sct/netboot/cold-load-stream.lisp`
- `genera-original/sys.sct/embedding/macivory/interface-support/cold-load.c`

---

## Executive Summary

This report establishes the authoritative specification for Milestone 3 (Autoboot Cold Load Command Execution & Stream Protocol) based on direct analysis of Sun-UX C sources and Genera 8.3 substrate files.

Key discoveries:
1. **Packet Word Layout**: Cold Load stream packets are 32-bit words where the opcode is strictly packed in bits `<31:24>` (`(word >> 24) & 0xFF`), modifiers or coordinate Y are packed in bits `<23:12>`, and character code or coordinate X are packed in bits `<11:0>`.
2. **Display Queue Opcodes**: Full set of 9 display stream opcodes (`clsoDrawChar` 0000L, `clsoSetCursorpos` 0001L, `clsoClearRestOfLine` 0002L, `clsoClearRestOfWindow` 0003L, `clsoDisplayLozengedString` 0004L, `clsoLozengedChar` 0005L, `clsoBeep` 0012L, `clsoSelect` 0013L, `clsoDeselect` 0014L).
3. **Keyboard Queue Opcodes**: `clsoInputChar` (`0200L` = 0x80) and `clsoSetSize` (`0201L` = 0x81). Modifiers are packed in bits `<23:12>`: Control = bit 0 (0x001), Meta = bit 1 (0x002), Super = bit 2 (0x004), Hyper = bit 3 (0x008).
4. **Exact ASCII to LispM Translation Table**:
   - `\n` (ASCII 0012 octal = 10 dec = 0x0A) maps to `SK_Return` (`0215` octal = 141 dec = 0x8D).
   - `\r` (ASCII 0015 octal = 13 dec = 0x0D) maps to `SK_Line` (`0212` octal = 138 dec = 0x8A).
   - DEL (ASCII 0177 octal = 127 dec = 0x7F) maps to `SK_Rubout` (`0207` octal = 135 dec = 0x87).
   - Backspace `\b` (0010 octal = 8 dec) maps to `SK_Backspace` (`0210` octal = 136 dec = 0x88).
   - Tab `\t` (0011 octal = 9 dec) maps to `SK_Tab` (`0211` octal = 137 dec = 0x89).
   - Formfeed `\f` (0014 octal = 12 dec) maps to `SK_Page` (`0214` octal = 140 dec = 0x8C).
5. **Autoboot Prompt Detection & Flow Control**:
   - Gating condition: `EmbCommArea.fep_status == RunningFEPStatus && EmbQueueSpace(keyboard_input_queue) && !EmbCommArea.fep_error && !EmbCommArea.fep_busy`.
   - `fepstat` word (Slot 39): status in bits `<7:0>` (`RunningFEPStatus = 0`, `IdleFEPStatus = 1`, `HaltedFEPStatus = 255`), `fep_cursor` (bit 8), `fep_busy` (bit 9), `fep_error` (bit 10), `fep_lisp_is_loaded` (bit 11).
   - Execution lifecycle: Host sends commands line-by-line terminated by `\n` (`SK_Return`); after `\n`, host waits for `fep_busy` to clear before dispatching the next line. Upon booting Lisp, `fep_status` transitions to `IdleFEPStatus` (1).

---

## Features Discovered

| # | Category | Feature | Description | Inputs | Outputs | Error Behavior | Discovered Via |
|---|----------|---------|-------------|--------|---------|----------------|----------------|
| 1 | Display Output Queue | `clsoDrawChar` | Draw standard ASCII character at current cursor position; increments `current_x`. | 32-bit word: `<31:24>` = `0000L` (0x00), `<7:0>` = character code | Character rendered to screen grid, cursor advances by 1 character cell. | Ignored if `current_x >= width` or `current_y >= height`. | `symbolics_characters.h:90`, `cold_x.c:924-937` |
| 2 | Display Output Queue | `clsoSetCursorpos` | Move text cursor to explicit column `x` and line `y`. | 32-bit word: `<31:24>` = `0001L` (0x01), `<23:12>` = `y` (12 bits), `<11:0>` = `x` (12 bits) | Updates cursor position (`current_x = x`, `current_y = y`). In Sun-UX character mode, `character_width=1`, `line_height=1`. | Coordinates clamped or handled within screen boundaries. | `symbolics_characters.h:91`, `cold_x.c:938-941`, `netboot/cold-load-stream.lisp:61` |
| 3 | Display Output Queue | `clsoClearRestOfLine` | Clear all characters from `current_x` to end of current line `current_y`. | 32-bit word: `<31:24>` = `0002L` (0x02) | Clears line characters and truncates line length in screen buffer. | No-op if `current_x >= screen_array[current_y].length`. | `symbolics_characters.h:92`, `cold_x.c:949-955` |
| 4 | Display Output Queue | `clsoClearRestOfWindow` | Clear all lines below `current_y`, then falls through to clear remainder of current line. | 32-bit word: `<31:24>` = `0003L` (0x03) | Clears window buffer from `current_y + 1` down to bottom, resets light state, falls through to `clsoClearRestOfLine`. | Safe on empty window. | `symbolics_characters.h:93`, `cold_x.c:942-948` |
| 5 | Display Output Queue | `clsoDisplayLozengedString` | Set count of characters to render in outlined/lozenged face. | 32-bit word: `<31:24>` = `0004L` (0x04), `<23:0>` = character count | Sets `lozenged_characters_left` to count; sets text face to condensed outline. | Reverts to plain text face when remaining count reaches 0. | `symbolics_characters.h:94`, `macivory/substrate/Cold-Load.c:759` |
| 6 | Display Output Queue | `clsoLozengedChar` | Draw a single character in lozenged/boxed style; decrements lozenged count. | 32-bit word: `<31:24>` = `0005L` (0x05), `<7:0>` = character code | Character rendered with boxed/lozenged glyph, cursor advances. | Fallback renders as `[c]` or standard char. | `symbolics_characters.h:95`, `cold_x.c:925` |
| 7 | Display Output Queue | `clsoBeep` | Trigger audible terminal alert / bell. | 32-bit word: `<31:24>` = `0012L` (0x0A / 10 decimal) | Triggers host terminal bell (`XBell` or `\x07`). | Ignored during history replay. | `symbolics_characters.h:96`, `cold_x.c:956-958` |
| 8 | Display Output Queue | `clsoSelect` | Expose/raise console window, reset lozenged face, ring bell. | 32-bit word: `<31:24>` = `0013L` (0x0B / 11 decimal) | Maps window raised (`XMapRaised`) and rings bell. | Safe if already visible. | `symbolics_characters.h:97`, `cold_x.c:959-976` |
| 9 | Display Output Queue | `clsoDeselect` | Minimize / iconify console window. | 32-bit word: `<31:24>` = `0014L` (0x0C / 12 decimal) | Sends `WM_CHANGE_STATE` ClientMessage with `IconicState`. | Ignored if window manager unsupported. | `symbolics_characters.h:98`, `cold_x.c:977-987` |
| 10 | Keyboard Input Queue | `clsoInputChar` | Transmit keystroke packet from host to guest FEP. | 32-bit word: `<31:24>` = `0200L` (0x80), `<23:12>` = modifier bits, `<11:0>` = LispM key code | Pushed to `keyboard_input_queue`; asserts `ColdLoadInputSignal` (bit 0) in `host_to_guest_signals`. | Discarded or blocked if queue full. | `symbolics_characters.h:99`, `autoboot.c:90`, `cold_x.c:582` |
| 11 | Keyboard Input Queue | `clsoSetSize` | Notify guest FEP that terminal dimensions have changed. | 32-bit word: `<31:24>` = `0201L` (0x81) | Sent on `keyboard_queue` when terminal window size is configured or resized. | Guest updates window metrics from channel structure. | `symbolics_characters.h:100`, `cold_x.c:659` |
| 12 | Keyboard Translation | `ASCIItoLispM` | Character code conversion from Unix ASCII to Symbolics Lisp Machine character set. | ASCII byte (0..127) | Symbolics character code (e.g., `\n` -> `0215`, `\r` -> `0212`, DEL -> `0207`). | Unmatched characters pass through unchanged. | `symbolics_characters.h:109-114`, `autoboot.c:105-117` |
| 13 | Keyboard Translation | `LispMtoASCII` | Reverse conversion from Symbolics character code to Unix ASCII. | Symbolics character code (0..255) | Unix ASCII char code (e.g., `0215` -> `\n`, `0212` -> `\r`, `0207` -> `\x7F`). | Unmatched characters pass through unchanged. | `autoboot.c:119-129` |
| 14 | Keyboard Modifier Bits | Modifier Bitmask | Encoding of keyboard modifier state in `clsoInputChar`. | Modifier keys: Control, Meta, Super, Hyper | Bit 0 (0x1) = Control, Bit 1 (0x2) = Meta, Bit 2 (0x4) = Super, Bit 3 (0x8) = Hyper; placed at `<23:12>`. | Shift is factored into key resolution. | `cold_x.c:546-549`, `symbolics_characters.h:103` |
| 15 | Keyboard Reset Shortcut | Control-Hyper-Function Reset | Host trap to reset guest Ivory hardware on emergency keystroke. | `key == SK_Function` (0204) && `(bits & 9) == 9` (Control + Hyper) | Calls `EmbSendGuestReset()` to issue `IVORYRESET` ioctl. | Triggers guest hardware reset. | `cold_x.c:584-586` |
| 16 | Autoboot Flow Control | `manage_autoboot_input` | Feed command script characters to FEP command loop one line at a time. | Script file pointer `FILE *fp` | Injects characters into `keyboard_input_queue` until `\n` or EOF; returns 0 on newline, 1 on EOF, -1 on error. | Returns -1 if `fep_error` set; sleeps 250ms on EOF. | `autoboot.c:69-99`, `genera.c:564-575` |
| 17 | FEP Status Bits | `fepstat` Bitfield | 32-bit status register in `EmbCommArea` Slot 39 reporting FEP and guest state. | Guest FEP runtime updates | Bits `<7:0>` = `fep_status`, bit 8 = `fep_cursor`, bit 9 = `fep_busy`, bit 10 = `fep_error`, bit 11 = `fep_lisp_is_loaded`. | Non-zero `fep_error` halts autoboot runner. | `embed.h:209-224`, `map.c:240-252` |
| 18 | Command History Buffer | `command_history` | Ring buffer in `EmbColdLoadChannel` recording the last 128 display commands. | Display command words emitted by guest | Buffer of size 128 (`COLD_LOAD_HISTORY_SIZE`); replayed on display reopen starting from first `clsoSetCursorpos`. | Wraps with `command_history_wrapped_p`. | `embed.h:508, 527-528`, `cold_x.c:871-895` |
| 19 | Progress Bar & Run Lights | Cold Load Progress Reporting | Progress indicator and run light bar rendered in cold load console. | `progress_numerator`, `progress_denominator`, `string` in channel | Renders progress bar and disk (2), process (3), net (5), netboot (7) lights. | Cleared by `reset_light_state()`. | `embed.h:520-524`, `cold_x.c:84-96, 650-658` |

---

## Edge Cases

| # | Feature | Input | Observed Behavior |
|---|---------|-------|-------------------|
| 1 | `clsoClearRestOfWindow` Fallthrough | `clsoClearRestOfWindow` (0003L) packet | Clears lines `current_y + 1` to bottom, resets run lights, and intentionally falls through directly into `clsoClearRestOfLine` without a `break` statement (`cold_x.c:948-949`), clearing the tail of `current_y`. |
| 2 | `clsoSetCursorpos` History Gating | History replay on new display connection | `replay_command_history()` discards all commands in `command_history` prior to the first `clsoSetCursorpos` (`cold_x.c:885`), preventing corrupt rendering of partial line fragments. |
| 3 | Unix Linefeed vs Carriage Return Mapping | Character `\n` (0x0A) vs `\r` (0x0D) | `\n` maps to `SK_Return` (`0215` octal = 141), which submits commands to the FEP command interpreter. `\r` maps to `SK_Line` (`0212` octal = 138), which in Genera acts as Line/Newline continuation. |
| 4 | Delete / Rubout Character Code | Rubout key or DEL (`0177` octal = 127 = 0x7F) | Maps to `SK_Rubout` (`0207` octal = 135 dec = 0x87). In `cold-load-stream.lisp:192-203`, receiving `SK_Rubout` triggers `COLD-LOAD-ERASE-CHARS` in the rubout handler. It is NOT `0177` on the guest! |
| 5 | Autoboot Line-at-a-Time Yielding | Script line `Show Status\n` | `manage_autoboot_input` queues `'S','h','o','w',' ','S','t','a','t','u','s'` and `0215` (`SK_Return`), then immediately returns `0` upon encountering `\n` (`autoboot.c:91-92`). It does NOT queue subsequent lines until the FEP clears `fep_busy`. |
| 6 | Autoboot EOF without Lisp Running | End of autoboot script reached (`EOF` / -1) | If `EOF` is reached but `EmbCommArea.fep_status` is not `IdleFEPStatus` (1), host logs: `"Autoboot file has finished, but Lisp isn't running"` (`genera.c:573`). Successful boot transitions `fep_status` from `RunningFEPStatus` (0) to `IdleFEPStatus` (1). |
| 7 | Zero Opcode with Argument in Bits <23:16> | Legacy test packets | While canonical layout puts opcode in `<31:24>`, emulator backwards-compatibility detects legacy middle byte opcodes (`(word >> 16) & 0xFF`) when high byte is 0. |
| 8 | Window Sizing Metrics in Sun-UX | Terminal dimension configuration | Sun-UX sets `cold_channel->character_width = 1` and `cold_channel->line_height = 1` (`cold_x.c:646-647`). Consequently, `clsoSetCursorpos` coordinates represent character cell indices (0..80, 0..24), not pixel coordinates. |

---

## Detailed Specification Findings

### 1. Cold Load Stream 32-Bit Word Architecture & Macros

In `symbolics_characters.h`:
```c
#define clOpCode(op)           (((op) >> 24) & 0xff)
#define clOpBits(op)           (((op) >> 12) & 0xfff)
#define clOpChar(op)           ((op) & 0xff)
#define clMakeOp(code,bits,char) (((code) << 24) | (((unsigned long)(bits)) << 12) | ((unsigned long)(char) & 0xff))
```

Bitfield allocation:
```
+----------------+----------------+----------------+----------------+
|  Bits <31:24>  |  Bits <23:12>  |  Bits <11:0>   |  Bits <7:0>    |
|     Opcode     | Modifier/Y-pos |     X-pos      | Character Code |
+----------------+----------------+----------------+----------------+
```

### 2. Display Queue Operation Codes (`display_output_queue`)

| Constant | Octal | Decimal | Hex | Description |
|---|---|---|---|---|
| `clsoDrawChar` | `0000L` | 0 | `0x00` | Draw character code in bits `<7:0>` at current position |
| `clsoSetCursorpos` | `0001L` | 1 | `0x01` | Set cursor position: `<23:12>` = Y, `<11:0>` = X |
| `clsoClearRestOfLine` | `0002L` | 2 | `0x02` | Clear line from cursor position to right edge |
| `clsoClearRestOfWindow` | `0003L` | 3 | `0x03` | Clear window from line `y+1` down, then clear line `y` |
| `clsoDisplayLozengedString` | `0004L` | 4 | `0x04` | Prepare to draw `arg` lozenged characters |
| `clsoLozengedChar` | `0005L` | 5 | `0x05` | Draw lozenged character code in bits `<7:0>` |
| `clsoBeep` | `0012L` | 10 | `0x0A` | Audible alert / bell |
| `clsoSelect` | `0013L` | 11 | `0x0B` | Activate and raise cold load window |
| `clsoDeselect` | `0014L` | 12 | `0x0C` | Iconify cold load window |

### 3. Keyboard Queue Operation Codes (`keyboard_input_queue`)

| Constant | Octal | Decimal | Hex | Description |
|---|---|---|---|---|
| `clsoInputChar` | `0200L` | 128 | `0x80` | Keystroke input: `<23:12>` = modifier bits, `<11:0>` = key |
| `clsoSetSize` | `0201L` | 129 | `0x81` | Inform guest that window dimensions changed |

### 4. Keyboard Modifier Encoding

In `cold_x.c:546-549`:
- **Bit 0 (value 1)**: Control
- **Bit 1 (value 2)**: Meta
- **Bit 2 (value 4)**: Super
- **Bit 3 (value 8)**: Hyper

Packet assembly:
```c
word = (clsoInputChar << 24) | ((modifiers & 0xFFF) << 12) | (lispm_code & 0xFFF);
```

Special reset sequence:
`key == SK_Function (0204)` with `modifiers == 9` (Control + Hyper) triggers hardware guest reset.

### 5. Authoritative Character Translations

From `symbolics_characters.h:109-114`:
```c
#define ASCIItoLispMTranslations { 0010, 0210, \
                                   0011, 0211, \
                                   0012, 0215, \
                                   0014, 0214, \
                                   0015, 0212, \
                                   0177, 0207 }
```

Exact mapping table:
- **`\b` (ASCII 0010 octal = 8 = 0x08)** $\to$ `SK_Backspace` (`0210` octal = 136 dec = 0x88)
- **`\t` (ASCII 0011 octal = 9 = 0x09)** $\to$ `SK_Tab` (`0211` octal = 137 dec = 0x89)
- **`\n` (ASCII 0012 octal = 10 = 0x0A, Linefeed)** $\to$ `SK_Return` (`0215` octal = 141 dec = 0x8D)
- **`\f` (ASCII 0014 octal = 12 = 0x0C, Formfeed)** $\to$ `SK_Page` (`0214` octal = 140 dec = 0x8C)
- **`\r` (ASCII 0015 octal = 13 = 0x0D, Carriage Return)** $\to$ `SK_Line` (`0212` octal = 138 dec = 0x8A)
- **DEL (ASCII 0177 octal = 127 = 0x7F, Delete)** $\to$ `SK_Rubout` (`0207` octal = 135 dec = 0x87)
- **ESC (ASCII 0033 octal = 27 = 0x1B)** $\to$ `SK_Escape` (`0237` octal = 159 dec = 0x9F) (per `coldmap` in `cold_x.c:163`)
- All printable ASCII characters `0x20` .. `0x7E` map directly to `c as u32`.

### 6. Autoboot Flow Control and Prompt Gating

In `autoboot.c:82-93`:
```c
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
```

Host transmission requirements:
1. Gated by `fep_status == RunningFEPStatus` (0).
2. Gated by `!fep_busy`: Host must not transmit when FEP is processing a command.
3. Gated by `!fep_error`: Host must abort if an error occurs.
4. Line synchronization: One line transmitted per cycle. Sending `\n` triggers a yield to allow the guest FEP to set `fep_busy` and evaluate the line.
5. Boot completion: Successful boot of Lisp causes `fep_status` to transition to `IdleFEPStatus` (1).

### 7. Communication Area `fepstat` Layout (Slot 39)

In `embed.h:209-224`:
```c
union {
    long fepstat_word;
    struct {
        int fepstat_pad:20,           /* Bits <31:12> */
            fepstat_lisp_is_loaded:1, /* Bit 11 */
            fepstat_error:1,          /* Bit 10 */
            fepstat_busy:1,           /* Bit 9 */
            fepstat_cursor:1,         /* Bit 8 */
            fepstat_status:8;         /* Bits <7:0> */
    } bits;
} fepstat;
```

Status codes (`fepstat_status`):
- `RunningFEPStatus = 0`: FEP is executing.
- `IdleFEPStatus = 1`: Lisp is running (FEP is idle).
- `HaltedFEPStatus = 255`: FEP has halted into SPY.

Prompt readiness predicate:
`is_prompt_ready = (status == RunningFEPStatus) && !busy && !error;`
