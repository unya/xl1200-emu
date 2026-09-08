# Specification Report: Sun-UX Interactive Terminal Streaming & Live FEP Console Interaction

**Author / Agent Profile**: `teamwork_preview_spec_miner` (`.agents/explorer_ux_m4_1`)  
**Target Milestone**: Milestone 4 — Interactive Terminal Streaming & Live FEP Console Interaction (Feature 13)  
**Authoritative Sources**:
- Sun-UX C Support Implementation (`genera-original/sun/sun-ux-support/src/`):
  - `boot.c`: Interactive boot, communication area validation, reset loop, lock management (`/etc/ivory%d.pid`), and alarm timer.
  - `cold_x.c`: Cold Load stream event loop, output command decoding (`handle_output_command`), ring buffer history, keyboard event translation, run light bars.
  - `autoboot.c`: Automated stream pump (`manage_autoboot_input`), flow-control gating, EOF/newline handling, character translation tables (`ASCIItoLispM`, `LispMtoASCII`).
  - `ivory_embed.c` & `embed.c`: Circular queue primitives (`EmbQueuePutWord`, `EmbQueueTakeWord`, `EmbQueueSpace`, `EmbQueueFilled`), signal triggering.
  - `embed.h`: `EmbCommArea`, `EmbColdLoadChannel`, `EmbChannelType`, bitfield layouts (`fepstat`, `fep_status`, `fep_busy`, `fep_error`, `fep_cursor`).
  - `life.h`: VME slave buffers, memory sizes, `IvoryConfig`.
  - `symbolics_characters.h`: Symbolics control keys (`SK_*`), Cold Load opcodes (`clso*`), opcode extraction macros (`clOpCode`, `clOpBits`, `clOpChar`, `clMakeOp`), and translation arrays (`ASCIItoLispMTranslations`).
  - `genera.c`: Main supervisor loop (`run_cold_load`), non-blocking `select()` polling, signal handlers (`SIGINT`, `SIGHUP`, `SIGTERM`, `SIGCHLD`), autoboot lifecycle.
  - `test.c`: Terminal attribute inspection and mode manipulation (`TCGETA`, `TCSETAF`).
  - `serial.c`: Termios configuration (`c_cflag`, `c_iflag`, `c_oflag`, `c_lflag`, baud rates, flow control).
- MacIvory Coprocessor Substrate (`docs/reference/macivory/substrate/Cold-Load.c`, `ASCII-LispM-Code-Conversions.c`).
- Genera 8.3 UX Installation Guide: `bitsavers/software/genera_8/Genera_8.3_Software_Installation_Guide_for_UX_Family_Machines.pdf`.
- Project Architectural Baseline: `docs/DEVELOPER_GUIDE.md`, `docs/reference/ux1200-hardware-memory-map.md`, `AGENTS.md`.

---

## 1. Executive Summary

Milestone 4 requires providing an interactive terminal streaming mode (`--ux1200 --no-gui`) that connects the host's standard input and standard output directly to the guest Symbolics Ivory Cold Load channel (`EmbColdLoadChannel`, Type 6). This allows live human or automated interaction with the running Front End Processor (FEP) prompt (`FEP> `) and Genera cold load streams in headless environments, CI pipelines, and PTY/terminal multiplexers.

Analysis of the authoritative Sun-UX C sources reveals a comprehensive, battle-tested life-support protocol:
1. **Terminal Console Attachment**: Handshakes with the shared `EMB-COMMUNICATION-AREA` at `0o001011000` (`'DBME'` / `"EMBD"`), monitors the FEP state machine (`fep_status`, `device_prom_reset_request_count`), verifies channel ownership (`cold_channel->selproc`), and registers I/O interest.
2. **Terminal Raw Mode Configuration**: The host terminal must operate in non-canonical raw mode (`~ICANON`, `~ECHO`, `~ISIG`, `~ICRNL`) with non-blocking I/O (`VMIN = 0`, `VTIME = 0` or `O_NONBLOCK`). Because the FEP itself maintains the terminal grid, command editing, rubout erasure, and echo, host local echo must be suppressed to prevent double-echoing, and `\r`/`\n` distinction must be preserved.
3. **Keyboard Ingestion & Translation**: Keystrokes are encoded as 32-bit packets `(clsoInputChar << 24) | (modifiers << 12) | lispm_char`. Sun-UX specifies exact translation rules (`symbolics_characters.h`) where Unix `\n` (LF, 0x0A) maps to `SK_Return` (0215 octal = 141), which executes FEP commands; `\r` (CR, 0x0D) maps to `SK_Line` (0212 octal = 138); and DEL (0x7F) maps to `SK_Rubout` (0207 octal = 135).
4. **Display Output & Drawing Opcodes**: Words dequeued from `display_output_queue` contain drawing commands in bits `<31:24>` and arguments in bits `<23:0>`. The primary opcodes are `clsoDrawChar` (0), `clsoSetCursorpos` (1), `clsoClearRestOfLine` (2), `clsoClearRestOfWindow` (3), `clsoDisplayLozengedString` (4), `clsoLozengedChar` (5), and `clsoBeep` (10 / 0o0012). These translate directly to ANSI terminal escape sequences (`\x1b[{row};{col}H`, `\x1b[K`, `\x1b[J`, `\x1b[7m`, `\x07`).
5. **Flow Control & Signal Synchronization**: Ingestion is strictly gated on `fep_status == RunningFEPStatus && !fep_busy && !fep_error && queue_space > 0`. Transitioning the queue from empty to non-empty asserts `ColdLoadInputSignal` (bit 0) in `host_to_guest_signals` at slot 19. Polling timeouts in Sun-UX default to 250 ms (4 Hz) when idle, with zero-delay wakeups on active I/O.
6. **Robust Terminal Cleanup**: Raw terminal mode modifications must be protected by RAII drop guards and signal handlers (`SIGINT`, `SIGTERM`, `SIGHUP`) to guarantee terminal restoration upon emulator exit, panic, or user interrupt.

---

## 2. Features Discovered

| # | Category | Feature | Description | Inputs | Outputs | Error Behavior | Discovered Via |
|---|----------|---------|-------------|--------|---------|----------------|----------------|
| 1 | Lifecycle | Comm Area Validation & Handshake | Verifies version == 1, identifier == 'DBME' (0x44424D45), and discovers `cold_load_channel` pointer at slot 23 | Shared memory at `0o001011000` | Validated `EmbColdLoadChannel*` | Exits with error if clobbered (`boot.c:125-129`) | `boot.c:125`, `embed.h:188` |
| 2 | Lifecycle | FEP Boot & Reset Progress Sensing | Senses `fep_status == HaltedFEPStatus` and monitors `device_prom_reset_request_count` advancing as firmware loads | Comm area slot 39, slot 195 | Transition to `RunningFEPStatus` (0) | Triggers retry loop (up to 5x) or SIGALRM timeout (`boot.c:162-178`) | `boot.c:162`, `genera.c:493` |
| 3 | Lifecycle | Multi-Process Device Locking | Locks Ivory board against concurrent access via advisory file lock on `/etc/ivory%d.pid` | Device minor number, `fcntl(F_SETLK)` | Lock acquisition status (0 or -1) | Reports PID of holding process (`boot.c:201-256`) | `boot.c:201` |
| 4 | Terminal | Terminal Raw Mode Acquisition | Places stdin in non-canonical, raw mode: disables ICANON, ECHO, ISIG, ICRNL, and sets non-blocking read | Host `termios` struct via `tcgetattr` | Configured tty state | Reverts gracefully on failure; logs error | `serial.c:716`, `test.c:145` |
| 5 | Terminal | Terminal Attribute Restoration | Restores original `termios` configuration on exit, panic, or interrupt | Cached `struct termios` | Restored canonical terminal state | Installed via RAII Drop guard and signal handlers | `boot.c:258`, `genera.c:325` |
| 6 | Input | Packet Packing & Formatting | Packs keyboard character and modifiers into 32-bit packet `(clsoInputChar << 24) \| (mod << 12) \| char` | `lispm_char` (12-bit), `modifiers` (12-bit) | 32-bit command word | Rejects invalid characters; drops if queue full | `symbolics_characters.h:105`, `cold_x.c:582` |
| 7 | Input | ASCII to LispM Character Translation | Translates host character codes to Symbolics LispM codes according to `ASCIItoLispMTranslations` | Host ASCII byte (0x00..0x7F) | Symbolics character code | Passes unmapped printable ASCII through as-is | `symbolics_characters.h:109-114`, `autoboot.c:107` |
| 8 | Input | Newline (`\n`) to `SK_Return` Mapping | Maps Unix newline (`\n`, 0x0A) to `SK_Return` (0215 octal = 141), which triggers FEP command execution | `\n` (0x0A) | `SK_Return` (0215 / 141) | N/A (Standard command submit) | `symbolics_characters.h:111`, `autoboot.c:91` |
| 9 | Input | Carriage Return (`\r`) to `SK_Line` Mapping | Maps Unix CR (`\r`, 0x0D) to `SK_Line` (0212 octal = 138) | `\r` (0x0D) | `SK_Line` (0212 / 138) | N/A | `symbolics_characters.h:113` |
| 10 | Input | Rubout / DEL Character Translation | Maps ASCII DEL (`0x7F`) to `SK_Rubout` (0207 octal = 135) for character deletion in command line | ASCII 0x7F (DEL) | `SK_Rubout` (0207 / 135) | Erases previous char on FEP screen | `symbolics_characters.h:114` |
| 11 | Input | Backspace Character Translation | Maps ASCII BS (`0x08`) to `SK_Backspace` (0210 octal = 136) | ASCII 0x08 (BS) | `SK_Backspace` (0210 / 136) | Cursor moves left | `symbolics_characters.h:109` |
| 12 | Input | Tab Character Translation | Maps ASCII Tab (`0x09`) to `SK_Tab` (0211 octal = 137) | ASCII 0x09 (TAB) | `SK_Tab` (0211 / 137) | Completes tokens in FEP | `symbolics_characters.h:110` |
| 13 | Input | Page / Formfeed Translation | Maps ASCII FF (`0x0C`) to `SK_Page` (0214 octal = 140) | ASCII 0x0C (FF) | `SK_Page` (0214 / 140) | Refreshes/clears display window | `symbolics_characters.h:112` |
| 14 | Input | Escape / Abort Key Translation | Maps ASCII ESC (`0x1B`) and `Ctrl-C` (`0x03`) to `SK_Abort` (0221 octal) or `SK_Escape` (0237 octal) | ASCII 0x1B, 0x03 | `SK_Abort` (0221) / `SK_Escape` (0237) | Aborts running FEP command or entry | `symbolics_characters.h:75,84`, `cold_x.c:569` |
| 15 | Input | Modifier Bit Encoding | Encodes Control (`1 << 0`), Meta (`1 << 1`), Super (`1 << 2`), Hyper (`1 << 3`), Shift (`1 << 4`) | Modifier flags | Bits <23:12> in command word | Modifiers outside 12-bit range masked | `cold_x.c:583`, `symbolics_characters.h:103` |
| 16 | Input | Hardware Reset Keychord Trigger | Senses `SK_Function` with modifiers `Control | Hyper` (bits & 9 == 9) and issues hardware reset | Keychord `SK_Function` + bits | `ioctl(ivory_fd, IVORYRESET)` | Issues guest CPU reset | `cold_x.c:584-586` |
| 17 | Input | Flow Control Gating Check | Blocks input injection when `fep_status != Running \|\| fep_busy \|\| fep_error \|\| queue_space == 0` | FEP status bits, queue put/take | Delivery status (`Delivered`, `GatedBusy`, `QueueFull`) | Retries after sleep or returns error | `autoboot.c:82-85` |
| 18 | Input | Input Signal Handshake | Asserts `ColdLoadInputSignal` (bit 0) in `host_to_guest_signals` when putting to empty queue | Queue transition `put == take` | Signal bit 0 asserted | Guest CPU wakes from wait | `ivory_embed.c:123`, `ivory_embed.c:151` |
| 19 | Output | Display Queue Polling | Polls `display_output_queue` until empty (`EmbQueueFilled`), reading 32-bit command words | Shared queue head/tail pointers | Sequence of 32-bit command words | Yields when queue empty | `cold_x.c:902-913`, `genera.c:559` |
| 20 | Output | Opcode `clsoDrawChar` (0) | Draws printable character at current cursor position and increments `current_x` | Packet with opcode 0 | Character rendered, cursor advanced | Scrolls if exceeding width/height | `cold_x.c:924-937`, `Cold-Load.c:722` |
| 21 | Output | Opcode `clsoSetCursorpos` (1) | Positions cursor at `(X, Y)` where X = bits <11:0>, Y = bits <23:12> | Packet with opcode 1 | Cursor moved to `(x, y)` | Clamped to screen bounds (80x24) | `cold_x.c:938-941`, `Cold-Load.c:730` |
| 22 | Output | Opcode `clsoClearRestOfLine` (2) | Clears all cells on current line from `current_x` through right margin | Packet with opcode 2 | Line cleared; ANSI `\x1b[K` emitted | Truncates line buffer | `cold_x.c:949-955`, `Cold-Load.c:748` |
| 23 | Output | Opcode `clsoClearRestOfWindow` (3) | Clears screen from line `current_y + 1` to bottom, then clears rest of current line | Packet with opcode 3 | Window cleared; ANSI `\x1b[J` emitted | Falls through to ClearRestOfLine | `cold_x.c:942-948`, `Cold-Load.c:739` |
| 24 | Output | Opcode `clsoDisplayLozengedString` (4) | Sets counter for upcoming N characters to be displayed with lozenge styling | Packet with opcode 4, length N | `lozenged_characters_left = N` | Count clamped to screen width | `symbolics_characters.h:94`, `Cold-Load.c:759` |
| 25 | Output | Opcode `clsoLozengedChar` (5) | Draws character in lozenge style (reverse video / brackets `[c]`), decrements counter | Packet with opcode 5 | Reverse-video character emitted | Clears lozenge mode when count reaches 0 | `cold_x.c:925`, `Cold-Load.c:764` |
| 26 | Output | Opcode `clsoBeep` (10 / 0o0012) | Generates console audible or visual alert | Packet with opcode 10 (`0o0012`) | Bell character `\x07` (`\a`) emitted | Flushes immediately to audio/terminal | `cold_x.c:956-958`, `Cold-Load.c:774` |
| 27 | Output | Opcode `clsoSelect` (11 / 0o0013) | Guest indicates cold load console is selected and active | Packet with opcode 11 | Resets lozenge count, rings bell | N/A | `cold_x.c:959-976`, `Cold-Load.c:779` |
| 28 | Output | Opcode `clsoDeselect` (12 / 0o0014) | Guest indicates cold load console is deselected / inactive | Packet with opcode 12 | Marks channel inactive | N/A | `cold_x.c:977-987`, `Cold-Load.c:796` |
| 29 | Output | ANSI Terminal Escapes Translation | Translates cursor moves and clears to standard VT100/ANSI sequences (`\x1b[row;colH`, `\x1b[K`, `\x1b[J`) | Cold load opcodes | Formatted ANSI escape bytes on stdout | Falls back to plain text if stdout is not a tty | `cold_x.c:924-958` |
| 30 | Output | Immediate Stdout Flushing | Explicitly flushes stdout after emitting prompt or character sequences | Emitted character bytes | Immediate terminal visibility | Avoids partial buffer stalls | `autoboot.c:86-93`, `test.c:143` |
| 31 | History | Ring Buffer Command History | Records last 128 output command words in `command_history` ring buffer in channel header | Emitted 32-bit command words | Ring buffer entries at index 0..127 | Wraps index and sets `command_history_wrapped_p = 1` | `cold_x.c:905-909`, `embed.h:528` |
| 32 | History | Full Screen Refresh from History | Replays history from oldest entry, suppressing output until first `clsoSetCursorpos` encountered | History ring buffer, wrap flag | Complete screen reconstructed | Safely skips orphan drawing fragments | `cold_x.c:880-891`, `Cold-Load.c:655` |
| 33 | Signals | Process Signal Trapping | Traps `SIGINT`, `SIGTERM`, `SIGHUP` to cleanly close console, unhook selects, and restore tty | POSIX OS signals | Graceful cleanup and exit(0) | Cleans up without leaving orphaned raw terminal | `genera.c:325-327`, `genera.c:446` |
| 34 | Signals | Boot Watchdog Alarm (`SIGALRM`) | Sets 60-second alarm during cold boot to prompt user if FEP fails to transition to Running | `alarm(60)` | Interactive prompt ("Disable, Wait, Stop") | Allows user to disable life support or retry | `boot.c:193-196`, `boot.c:299-358` |
| 35 | Autoboot | Scripted Command Stream Pump | Automated feeder that streams commands from file or stdin (`-autoboot -`), one line per prompt | File pointer / stdin | Sequential commands injected into keyboard queue | Returns -1 on FEP error, 1 on EOF, 0 on newline | `autoboot.c:69-99`, `genera.c:564` |
| 36 | Timing | Select & Polling Interval | Coordinates multiplexing between guest queues, host stdin, and timers using 250ms idle timeouts | `select()` timeout `tv_usec = 250000` | Responsive polling without 100% host CPU spin | Wakes immediately upon queue signal | `genera.c:538-540`, `boot.c:173` |

---

## 3. Edge Cases

| # | Feature | Input | Observed Behavior |
|---|---------|-------|-------------------|
| 1 | Keyboard Translation | Enter key in Raw Terminal (`\r` = 0x0D) vs Cooked Mode (`\n` = 0x0A) | In raw mode, pressing Enter produces `\r` (0x0D). Per Sun-UX spec, `ASCIItoLispM('\r')` yields `SK_Line` (0212 / 138), whereas `ASCIItoLispM('\n')` yields `SK_Return` (0215 / 141). If raw terminal input does not translate `\r` to `SK_Return`, the FEP treats Enter as a linefeed instead of command submission. In terminal streaming mode, Enter (`\r` or `\n`) must be normalized to `SK_Return` (0215). |
| 2 | Keyboard Translation | Backspace Key (`0x08`) vs Delete Key (`0x7F`) | Modern terminals generate `0x7F` (DEL) when pressing Backspace. `ASCIItoLispM(0x7F)` maps to `SK_Rubout` (0207 octal = 135 decimal). In the FEP, `SK_Rubout` erases the preceding character on screen and retracts the buffer index. If sent as `SK_Backspace` (136), the FEP may only move the cursor without erasing the character. |
| 3 | Terminal Mode | Host Local Echo (`ECHO`) remaining enabled in Terminal Mode | If `ECHO` is not disabled via `termios`, the host terminal driver locally prints typed characters while the FEP guest CPU also echoes them back via `clsoDrawChar`. The user sees doubled input (e.g. `SShhooww  SSttaattuuss`). Disabling `ECHO` ensures pure guest-driven echo. |
| 4 | Terminal Mode | Raw Mode Newline Formatting (`OPOST` / `ONLCR`) | In terminal raw mode (`~OPOST`), stdout does not translate `\n` to `\r\n`. Emitting `\n` alone moves the cursor down by one row without returning to column 0 ("staircase effect"). In raw terminal streaming, newlines must be explicitly emitted as `\r\n` unless cursor positioning is used. |
| 5 | ANSI Escapes | Arrow Keys / Escape Sequences (`\x1b[A`, `\x1b[B`, `\x1b[C`, `\x1b[D`) | Pressing arrow keys sends 3-byte escape sequences. If the host injector feeds bytes individually without escape sequence decoding, the FEP receives `0x1B` (`SK_Escape` / `SK_Abort`), which aborts the command line! Arrow keys must be translated to FEP line navigation commands (`Ctrl-P` for Up, `Ctrl-N` for Down, `Ctrl-B` for Left, `Ctrl-F` for Right) or swallowed. |
| 6 | Flow Control | Input Injected while `fep_busy == 1` | When FEP is executing a command (e.g. `Show Status` or disk read), `fepstat.fep_busy` is set to 1. In `autoboot.c:85`, input injection is immediately suspended while `fep_busy` is true. Injecting keystrokes during `fep_busy` causes characters to be discarded or interleaved into subsequent prompts. |
| 7 | Flow Control | Queue Wrap / Contention (`put == take_index`) | In circular queues (`EmbQueue`), `put == take` signifies an empty queue. If the host attempts to write when `EmbQueueSpace == 0`, `ivory_embed.c:117` spins in a tight loop `while (put == qp->take_index)`. In the emulator, host injection must check `space > 0` before writing to avoid deadlock. |
| 8 | Signal Handshake | Signal Assertion on Empty Queue Transition | When `original_put == take_index` (queue was previously empty), `ivory_embed.c:123` calls `EmbSendSignal(EmbCommAreaPtr, qp->signal)`. For `ColdLoadChannel`, this sets `ColdLoadInputSignal` (bit 0) in `host_to_guest_signals`. Failing to assert this bit leaves the guest CPU in an idle polling wait loop. |
| 9 | Output Formatting | Lozenged Character String Rendering (`clsoDisplayLozengedString` & `clsoLozengedChar`) | FEP outputs lozenged strings (e.g. `[FEP]` or status tags). In GUI mode, this renders outlined Bitstream fonts. In terminal streaming mode, this must be rendered using ANSI reverse video (`\x1b[7m...\x1b[0m`) or bracketed text (`[...]`). If count is set via `clsoDisplayLozengedString`, the style must persist for exactly N subsequent characters. |
| 10 | Output Formatting | ClearRestOfWindow Fallthrough to ClearRestOfLine | In `cold_x.c:948` and `Cold-Load.c:746`, `clsoClearRestOfWindow` explicitly falls through into `clsoClearRestOfLine` without a `break`. It first clears lines below the cursor, and then clears the remainder of the current line from cursor X to margin. Emulators must mimic this fallthrough to avoid leaving phantom text on the current line. |
| 11 | History Replay | Orphan Output Commands before First `clsoSetCursorpos` | When replaying history during screen redraw (`cold_x.c:885`), `have_pos` remains false until a `clsoSetCursorpos` command is encountered. Output commands before the first position command are discarded to prevent drawing characters at undefined coordinates. |
| 12 | Terminal Teardown | Process Killed via SIGINT / Crash leaving Raw Terminal | If the emulator process terminates abruptly while stdin is in raw mode, the host shell becomes unusable (no echo, newlines corrupted). Installing an RAII drop guard and signal hooks guarantees `tcsetattr(STDIN_FILENO, TCSANOW, &orig)` executes even on panics. |

---

## 4. Deep-Dive Specification & Architectural Mechanics

### A. Terminal Console Attachment & Lifecycle
In Sun-UX, the cold load console is initiated as part of the life-support bootstrap:
1. **Communication Area Mapping**:
   The host opens `/dev/ivory` or maps shared memory at `0o001011000`. The header is verified against `version == 1` and magic identifier `0x44424D45` (`'DBME'` on big-endian Sun, evaluating as `"EMBD"` on little-endian Ivory).
2. **Device PROM & FEP State Machine**:
   - The host checks `EmbCommArea.fepstat`:
     - If `fep_status == HaltedFEPStatus` (-1 / 255), the host pulses reset (`ioctl(ivory_fd, IVORYINIT)`).
     - The host watches `EmbCommArea.device_prom_reset_request_count` increment as the device PROM completes self-test.
     - When `fep_status` reaches `RunningFEPStatus` (0), the FEP kernel is initialized and ready for console streaming.
3. **Channel Discovery**:
   - `cold_channel = (EmbColdLoadChannel *) EmbHostPtr(EmbCommArea.cold_load_channel)` (slot 23).
   - `keyboard_input_queue = (EmbQueue *) EmbHostPtr(cold_channel->keyboard_input_queue)`.
   - `display_output_queue = (EmbQueue *) EmbHostPtr(cold_channel->display_output_queue)`.
   - The channel maintains geometry: `display_width = 80`, `display_height = 24`, `character_width = 8`, `line_height = 16`.

### B. Termios Raw Mode Configuration Specification
To provide responsive, unbuffered character streaming matching the authentic FEP console experience:
1. **Termios Attributes to Clear**:
   - `c_lflag &= ~(ICANON | ECHO | ECHOE | ECHOK | ECHONL | ISIG | IEXTEN)`:
     - `~ICANON`: Disables line buffering; reads return immediately as keys are pressed.
     - `~ECHO`: Disables local echo. The guest FEP echoes typed characters via `clsoDrawChar`.
     - `~ISIG`: Disables POSIX signal generation for `^C`, `^Z`, `^\`, allowing `^C` (0x03) to be forwarded as `SK_Abort` (0221) and `^Z` to be forwarded as `SK_Suspend` (0201).
     - `~IEXTEN`: Disables extended input processing (like `^V`).
   - `c_iflag &= ~(IXON | IXOFF | ICRNL | INLCR | IGNCR)`:
     - `~IXON | ~IXOFF`: Disables software flow control (`^S` / `^Q`).
     - `~ICRNL`: Prevents translating `\r` to `\n`, preserving distinct Enter keycodes.
   - `c_oflag &= ~(OPOST)`:
     - Disables post-processing so ANSI escape sequences pass through transparently.
2. **Non-Blocking Read Configuration**:
   - Set `c_cc[VMIN] = 0` and `c_cc[VTIME] = 0`, or configure stdin file descriptor with `O_NONBLOCK` via `fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK)`.
   - Reads return immediately with 0 bytes if no key is available, allowing the emulator loop to continue stepping guest CPU cycles without hitching.

### C. Stdin Ingestion & Character Translation Specification
1. **Packet Structure (`keyboard_input_queue`)**:
   - Each queue slot is a 32-bit word:
     ```
     Bits <31:24>: clsoInputChar (0o0200 = 128 = 0x80)
     Bits <23:12>: Modifier bitmask (12 bits)
     Bits <11:0> : Symbolics LispM Character Code (12 bits)
     ```
2. **Modifier Bits**:
   - Bit 0: `CONTROL` (`0x001`)
   - Bit 1: `META` (`0x002`)
   - Bit 2: `SUPER` (`0x004`)
   - Bit 3: `HYPER` (`0x008`)
   - Bit 4: `SHIFT` (`0x010`)
3. **Translation Mapping Table**:
   - `0x08` (BS)  $\to$ `SK_Backspace` (`0o0210` = 136)
   - `0x09` (TAB) $\to$ `SK_Tab` (`0o0211` = 137)
   - `0x0A` (LF)  $\to$ `SK_Return` (`0o0215` = 141) — **Submits FEP command**
   - `0x0D` (CR)  $\to$ In raw terminal mode: normalized to `SK_Return` (`0o0215` = 141)
   - `0x0C` (FF)  $\to$ `SK_Page` (`0o0214` = 140)
   - `0x7F` (DEL) $\to$ `SK_Rubout` (`0o0207` = 135) — **Erases character on FEP screen**
   - `0x03` (`^C`) $\to$ `SK_Abort` (`0o0221` = 145)
   - `0x1B` (ESC) $\to$ `SK_Escape` (`0o0237` = 159)
   - Standard ASCII (`0x20` .. `0x7E`) $\to$ Direct ASCII code (`c as u32`)

### D. Display Queue Polling & Drawing Opcode Specification
Words popped from `display_output_queue` are decoded as `opcode = (word >> 24) & 0xFF`, `arg = word & 0x00FFFFFF`:
1. **`clsoDrawChar` (`0o0000` / 0)**:
   - Low byte `arg & 0xFF` is the Symbolics character code.
   - Decoded via `lispm_to_ascii_ux()`:
     - `SK_Return` (141) $\to$ `\n` (or `\r\n` in raw mode)
     - `SK_Line` (138) $\to$ `\r\n`
     - `SK_Backspace` (136) $\to$ `\x08`
     - `SK_Rubout` (135) $\to$ `\x08 \x08` (backspace, space, backspace in terminal grid)
     - Printable characters $\to$ Direct emit to stdout.
2. **`clsoSetCursorpos` (`0o0001` / 1)**:
   - Low 12 bits `arg & 0xFFF` = X coordinate.
   - Middle 12 bits `(arg >> 12) & 0xFFF` = Y coordinate.
   - Character column $col = X / character\_width$ (or $X$ if cell units).
   - Row $row = Y / line\_height$ (or $Y$ if cell units).
   - In ANSI terminal: Emit `\x1b[{row+1};{col+1}H`.
3. **`clsoClearRestOfLine` (`0o0002` / 2)**:
   - In ANSI terminal: Emit `\x1b[K`.
4. **`clsoClearRestOfWindow` (`0o0003` / 3)**:
   - In ANSI terminal: Emit `\x1b[J` (clears rest of screen and falls through to clear rest of current line).
5. **`clsoDisplayLozengedString` (`0o0004` / 4)**:
   - Count $N = arg \& 0xFFFFFF$.
   - Activates reverse video mode `\x1b[7m` for next $N$ characters.
6. **`clsoLozengedChar` (`0o0005` / 5)**:
   - Emits `\x1b[7m{ch}\x1b[0m` or `[{ch}]`.
7. **`clsoBeep` (`0o0012` / 10 decimal)**:
   - Emits audible bell: `\x07`.
8. **Flush Requirement**:
   - `std::io::stdout().flush()` must be invoked after processing each display batch to ensure prompt strings (e.g. `FEP> `) without trailing newlines are immediately displayed.

### E. Flow Control & Polling Architecture
1. **Flow Control Invariants**:
   - Host must evaluate the following guard before injecting each character:
     ```rust
     let comm = bus.read_word(Address(EMB_COMM_AREA_ADDRESS + slot::FEP_STATUS)).data();
     let status = FepCommStatus::from_u32(comm);
     let can_inject = status.status == FEPStatus::Running
         && !status.busy
         && !status.error
         && keyboard_queue.space(bus) > 0;
     ```
2. **Interrupt & Signal Protocol**:
   - When placing a character into an empty keyboard queue (`original_put == take_index`), host asserts:
     ```rust
     let signals = bus.read_word(Address(EMB_COMM_AREA_ADDRESS + slot::HOST_TO_GUEST_SIGNALS)).data();
     bus.write_word(
         Address(EMB_COMM_AREA_ADDRESS + slot::HOST_TO_GUEST_SIGNALS),
         Word::new(CdrCode::Next, DataType::Fixnum, signals | signal::ColdLoadInputSignal),
     );
     ```
3. **Execution Loop Scheduling**:
   - The CLI run loop executes in chunks (e.g. 500-1,000 CPU instruction steps per iteration).
   - Between chunks, the emulator polls:
     1. Non-blocking stdin read $\to$ inject into `pending_keys`.
     2. Gated injection into `keyboard_input_queue` $\to$ signal assertion if empty.
     3. Drain `display_output_queue` $\to$ decode opcodes $\to$ emit ANSI sequences to stdout $\to$ `stdout().flush()`.
   - This keeps input latency well under 10 ms while sustaining maximum CPU stepping performance.

---

## 5. Verification & Acceptance Criteria Mapping

| Requirement | Acceptance Criterion | Verification Method |
|---|---|---|
| R4 (Interactive Terminal Streaming) | Live stdio/PTY streaming between host terminal and Cold Load queues in `--ux1200 --no-gui` | Run emulator CLI with `--ux1200 --no-gui`, pipe or type commands, and assert bidirectional prompt and response streaming. |
| R4 (Raw Mode & Signal Handling) | Terminal raw mode configured with no echo; restored cleanly on exit | Assert termios attributes during execution and verify canonical restoration upon exit via RAII drop. |
| R4 (Flow Control & Prompt Readiness) | Keystrokes injected only when `fep_status == Running && !fep_busy && !fep_error` | Unit and integration tests verify `send_char_gated()` returns appropriate `InjectionStatus` codes. |
| R5 (Anti-Cheating Invariant) | Genuine cycle progression, authentic ROM/kernel binaries, zero fake string injectors | Cycle counter advances $> 50,000$ cycles; stack pointer moves authentically; prompt generated by guest FEP code. |
| Workspace Regression | All existing unit and integration tests pass cleanly without regressions | `nix develop --command cargo test --workspace` passes 100%. |

