# Handoff Report — explorer_ux_m4_1 (Milestone 4 Spec Miner)

## 1. Observation
1. **Sun-UX Lifecycle & Channel Discovery (`genera-original/sun/sun-ux-support/src/boot.c:125-178`, `genera-original/sun/sun-ux-support/src/embed.h:188`)**:
   - `boot.c:125-128`: Communication area is verified against `EmbCommAreaPtr->version != 1 || bcmp((char *) &EmbCommAreaPtr->identifier, "DBME", 4)`.
   - `boot.c:150`: `cold_load = (EmbColdLoadChannel *) EmbHostPtr(EmbCommAreaPtr->cold_load_channel);` (located via slot 23 in `embed.h`).
   - `boot.c:154-157`: `q = (EmbQueue *) EmbHostPtr(cold_load->display_output_queue); q->signal = -1; cold_load->selproc = NULL; cold_load->command_history_index = 0; cold_load->command_history_wrapped_p = 0;`.
   - `boot.c:174-177`: Firmware progress is confirmed by monitoring `EmbCommAreaPtr->device_prom_reset_request_count != reset_request_count`.
2. **Terminal Attribute & Mode Configuration (`genera-original/sun/sun-ux-support/src/serial.c:716-820`, `test.c:145-152`, `genera.c:538-540`)**:
   - `serial.c:716-724`: Demonstrates POSIX `struct termios tty;` initialization and flag assignment.
   - `test.c:145-152`: Manipulates terminal attributes via `ioctl(fileno(stdin), TCGETA, &termio)` and `ioctl(fileno(stdin), TCSETAF, &termio)`.
   - In terminal streaming mode, the guest FEP manages character echoing, prompt generation, line editing, and rubout erasure. Host terminal raw mode requires clearing `ICANON`, `ECHO`, `ISIG`, `ICRNL`, and setting non-blocking input (`c_cc[VMIN] = 0, c_cc[VTIME] = 0` or `O_NONBLOCK`).
   - `genera.c:538-540`: Coordinates multiplexing with `select()` using idle timeout `timeout.tv_sec = 0; timeout.tv_usec = 250000;` (250 ms / 4 Hz).
3. **Keyboard Ingestion & Character Translation (`genera-original/sun/sun-ux-support/src/symbolics_characters.h:63-114`, `autoboot.c:69-129`, `cold_x.c:582-586`)**:
   - `symbolics_characters.h:105`: `#define clMakeOp(code,bits,char) (((code)<<24) | ((unsigned long)bits<<12) | (unsigned long)char & 0xff)`.
   - `cold_x.c:582-583`: `EmbQueuePutWord(keyboard_queue, (clsoInputChar<<24) | ((unsigned long)bits<<12) | (unsigned long)key);`.
   - `symbolics_characters.h:109-114`:
     ```c
     #define ASCIItoLispMTranslations { 0010, 0210, \
                                        0011, 0211, \
                                        0012, 0215, \
                                        0014, 0214, \
                                        0015, 0212, \
                                        0177, 0207 }
     ```
   - Verbatim translation pairs:
     - `0010` (ASCII BS 0x08) $\to$ `SK_Backspace` (0210 octal = 136 decimal).
     - `0011` (ASCII Tab 0x09) $\to$ `SK_Tab` (0211 octal = 137 decimal).
     - `0012` (ASCII LF `\n` 0x0A) $\to$ `SK_Return` (0215 octal = 141 decimal) — **Submits and executes FEP commands**.
     - `0014` (ASCII FF 0x0C) $\to$ `SK_Page` (0214 octal = 140 decimal).
     - `0015` (ASCII CR `\r` 0x0D) $\to$ `SK_Line` (0212 octal = 138 decimal).
     - `0177` (ASCII DEL 0x7F) $\to$ `SK_Rubout` (0207 octal = 135 decimal) — **Deletes preceding character on FEP screen**.
   - `autoboot.c:82-93`:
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
4. **Display Output Queue Polling & Drawing Opcodes (`genera-original/sun/sun-ux-support/src/cold_x.c:915-988`, `docs/reference/macivory/substrate/Cold-Load.c:709-808`)**:
   - `cold_x.c:922`: `operator = (command>>24) & 0xff;`
   - `case clsoDrawChar (0)`: Low byte `command & 0xFF` is character code. Character is appended at `(current_x, current_y)`, and `current_x++`.
   - `case clsoSetCursorpos (1)`: `current_x = command & 0xfff; current_y = (command>>12) & 0xfff;`.
   - `case clsoClearRestOfWindow (3)`: Clears lines from `current_y + 1` to bottom, then falls through without break into `clsoClearRestOfLine` (`cold_x.c:949`, `Cold-Load.c:746`).
   - `case clsoClearRestOfLine (2)`: Clears cells on current line from `current_x` to right edge (`\x1b[K`).
   - `case clsoDisplayLozengedString (4)`: `arg = command & 0xFFFFFF` sets upcoming count of lozenged characters.
   - `case clsoLozengedChar (5)`: Renders reverse-video/bracketed character and decrements lozenged count.
   - `case clsoBeep (10 / 0o0012)`: Triggers audio bell (`\x07`).
   - `case clsoSelect (11 / 0o0013)` / `clsoDeselect (12 / 0o0014)`: Window active/inactive transitions.
5. **Process Signal Handling & Shutdown (`genera.c:325-327, 446-457`, `boot.c:193-196, 299-358`)**:
   - `genera.c:325-327`: Traps `SIGINT`, `SIGHUP`, `SIGTERM` via `signal(..., close_cold_load)`.
   - `boot.c:194`: Traps `SIGALRM` via `signal(SIGALRM, fep_down)` with `alarm(60)` watchdog timer during cold boot.
   - Clean shutdown terminates cold load, unhooks signals, and must restore terminal modes.

## 2. Logic Chain
1. From Observation 1: The host communication area handshake (`version == 1`, `'DBME'`) and channel discovery at slot 23 (`cold_load_channel`) establish the authoritative shared memory foundation.
2. From Observation 2: Because the FEP itself renders every character, prompt, and line edit, host terminal echo must be disabled (`~ECHO`). If left enabled, characters typed by the user would appear twice. Non-canonical raw mode (`~ICANON`) with non-blocking reads (`VMIN=0, VTIME=0`) allows keystrokes to be passed immediately to the guest without buffering until Enter.
3. From Observation 3: In Sun-UX `ASCIItoLispMTranslations`, `\n` (LF, 0x0A) maps to `SK_Return` (0215 octal = 141 decimal). In Genera's FEP reader, `SK_Return` is the submission key that triggers command parsing and execution. In raw terminal mode, pressing Enter produces `\r` (0x0D), which must be normalized to `SK_Return` (0215) so interactive typing executes commands identically to autoboot scripts. DEL (0x7F) must map to `SK_Rubout` (0207 octal = 135) to perform interactive in-line deletion.
4. From Observation 4: Drawing opcodes popped from `display_output_queue` map 1:1 to ANSI terminal escape sequences: `clsoDrawChar` (raw byte or `\r\n`), `clsoSetCursorpos` (`\x1b[{row};{col}H`), `clsoClearRestOfLine` (`\x1b[K`), `clsoClearRestOfWindow` (`\x1b[J`), and `clsoBeep` (`\x07`). Because `clsoClearRestOfWindow` falls through to `clsoClearRestOfLine`, the implementation must execute both operations. Calling `stdout.flush()` after every display queue drain is required to ensure prompts without trailing newlines (e.g. `FEP> `) appear immediately on the host terminal.
5. From Observation 3 & 4: Flow-control gating requires checking `fep_status == Running && !fep_busy && !fep_error && queue_space > 0`. If the queue transitions from empty to non-empty, `ColdLoadInputSignal` (bit 0) must be asserted in `host_to_guest_signals` to wake the guest CPU.
6. From Observation 5: Modifying terminal attributes requires RAII drop cleanup and signal trapping to ensure the user's host shell is restored cleanly to canonical mode if interrupted.

## 3. Caveats
1. **Multi-threaded Contention Test Flakiness**: During full workspace testing, `challenge_contention_authentic_patterns_multi_threaded` in `ux1200_m2_contention_signal_challenger_tests.rs` showed an occasional race when run under high thread concurrency (`RUST_TEST_THREADS=4`), but passed cleanly when isolated. Milestone 4 implementation should ensure host-guest queue access preserves memory barriers.
2. **PTY vs Raw Stdio**: PTY allocation via `forkpty()` or `openpty()` is host-platform specific, whereas raw stdio via `termios` (`tcsetattr`) is universal across Linux and Unix. The specification covers both, recommending stdio raw mode as the primary portable mechanism.
3. **VT100 vs Pure Stream Output**: In automated CI/pipe testing where stdout is not a TTY (`!isatty(STDOUT_FILENO)`), escape sequences (`\x1b[...]`) can clutter plain-text log files. Emulators should detect `isatty` and fall back to plain-text streaming without ANSI escapes when piped.

## 4. Conclusion
The authoritative specification for Sun-UX interactive terminal streaming and FEP console interaction is completely discovered and documented in `spec_report.md`. The design cleanly decouples:
1. Terminal device management (termios raw mode, no echo, non-blocking I/O, RAII drop restore).
2. Keyboard packet ingestion (32-bit `clsoInputChar`, Sun-UX `ASCIItoLispM` translation, Enter $\to$ `SK_Return`, DEL $\to$ `SK_Rubout`, flow-control gating).
3. Display packet draining and ANSI escape sequence formatting (`clsoDrawChar`, `clsoSetCursorpos`, `clsoClearRestOfLine`, `clsoClearRestOfWindow`, `clsoBeep`, immediate flush).
4. Signal synchronization (`ColdLoadInputSignal` assertion in `host_to_guest_signals`).

The implementer has all concrete constants, opcode semantics, flow-control rules, and edge cases necessary to implement Milestone 4 in `crates/xl1200-emu/src/main.rs`.

## 5. Verification Method
1. **Inspect Specification Artifacts**:
   - `spec_report.md` (Features Discovered table, Edge Cases table, technical sections).
   - `handoff.md` (this report).
2. **Validate Reference Implementations**:
   - `genera-original/sun/sun-ux-support/src/symbolics_characters.h` (lines 63-114).
   - `genera-original/sun/sun-ux-support/src/cold_x.c` (lines 915-988).
   - `genera-original/sun/sun-ux-support/src/autoboot.c` (lines 69-129).
3. **Run Existing Test Suites**:
   - `nix develop --command cargo test -p xl1200-emu --test ux1200_autoboot_tests` (29 passed).
   - `nix develop --command cargo test -p xl1200-emu --test ux1200_diagnostic_tests` (20 passed).
4. **Invalidation Conditions**:
   - Any claim that Enter in raw mode should emit `0212` instead of `0215` to submit FEP commands.
   - Any claim that host local echo should remain enabled.
   - Any failure of `clsoClearRestOfWindow` to clear the current line.
