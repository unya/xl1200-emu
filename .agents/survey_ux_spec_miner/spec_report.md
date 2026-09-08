# Sun-UX (Solstice UX1200 / UX400) Life Support Specification Report

## Executive Summary

This report documents the exact architectural specifications, data structures, register constants, communication area layouts, queue formats, drawing opcodes, and character translations extracted directly from the canonical Sun-UX life support implementation in `genera-original/sun/sun-ux-support/src/` (`boot.c`, `ivory_reset.c`, `test.c`, `autoboot.c`, `cold_x.c`, `symbolics_characters.h`, `embed.h`, `life.h`, `map.c`, `ivory.c`, `ivory_life.c`, `ivory_signal.c`, `embinit.c`).

---

## Features Discovered

| # | Category | Feature | Description | Inputs | Outputs | Error Behavior | Discovered Via |
|---|----------|---------|-------------|--------|---------|----------------|----------------|
| 1 | Boot & Reset | `IVORYINIT` Hardware Reset Sequence | Host commands Ivory board to initialize; writes `MERLIN_VME_MAILBOX_INIT` (2) to mailbox register, delays 1ms, clears to 0; resets FEP status to `HaltedFEPStatus` (255) | `ivory_fd` ioctl `IVORYINIT` (cmd `_IO('I', 2)`) | Mailbox register pulsed; `fepstat_word = 0`, `fep_status = 255` | Returns `EACCES` if device not opened `FWRITE` | `ivory.c:331-337`, `ivory.c:440-451`, `life.h:85,164` |
| 2 | Boot & Reset | `IVORYRESET` Hardware Reset Sequence | Host commands Ivory board to reset; writes `MERLIN_VME_MAILBOX_RESET` (1) to mailbox register, delays 1ms, clears to 0 | `ivory_fd` ioctl `IVORYRESET` (cmd `_IO('I', 3)`) | Mailbox register pulsed with reset code | Returns `EACCES` if device not opened `FWRITE` | `ivory.c:339-344`, `ivory.c:444-451`, `life.h:84,165` |
| 3 | Boot & Reset | Device PROM Loading Handshake Loop | Host monitors `device_prom_reset_request_count` while issuing `IVORYINIT`; polls at 250ms intervals up to 20 times (5 sec) per attempt, retries up to 5 times | `IVORYINIT` ioctl, `EmbCommAreaPtr->device_prom_reset_request_count` | Increment of `device_prom_reset_request_count` confirms PROM is loading | Returns -1 and error message "Couldn't start Ivory" after 5 timeouts | `boot.c:160-190` |
| 4 | Boot & Reset | `ResetRequest` State Machine | Shared memory reset request protocol between guest and host | `EmbCommAreaPtr->reset_request` enum: `AreYouThere` (-4), `BootReset` (-3), `DevicePROMReset` (-2), `FEPReset` (-1), `NoReset` (0), `LispReset` (1) | Handled by `IvoryLife`: rewinds PROM, loads chunk, resets channels, or restarts applications; clears request to `NoResetRequest` (0) | Bogus reset request logged and cleared to `NoResetRequest` | `embed.h:102-110`, `ivory_life.c:229-267`, `ivory_reset.c:241-307` |
| 5 | Boot & Reset | Channel Reset Subroutine (`ResetCommArea`) | Resets all active virtual channels in `channel_table` upon `FEPResetRequest` or `LispResetRequest` | `EmbCommAreaPtr`, `unit` | Zeroes queue `put_index` and `take_index`; clears queue signals; purges caches; flushes network streams; sets `restart_applications = 1` on Lisp reset | Unknown channel types logged and skipped | `ivory_reset.c:74-307` |
| 6 | Boot & Reset | Host Locking Mechanism (`lock_ivory`) | Exclusive process locking of Ivory board to prevent simultaneous access | `ivory_fd`, `/etc/ivory%d.pid` (minor dev), `fcntl(F_SETLK, F_WRLCK)` | Lock acquisition status (0 = locked, 1 = warning, -1 = fatal error) | If `FL_LOCK_REQUIRED` and locked by another PID, reports locking PID and aborts | `boot.c:107-118`, `boot.c:201-256`, `describe.c:194-228` |
| 7 | Boot & Reset | FEP Timeout Watchdog (`fep_down`) | 60-second alarm timer monitoring FEP cold boot progression | `SIGALRM` signal, `EmbCommAreaPtr->fep_status` | Prompts user interactive choices: Disable life support ('d'), Wait another minute ('w'), Stop checking ('s') | Disables life support and exits if user chooses 'd' | `boot.c:193-196`, `boot.c:299-358` |
| 8 | Memory Map | UX1200S VME Slave Buffer Architecture | 1 MiB VMEbus slave window mapping Ivory shared RAM and control registers | Base `0xfac00000`, size 1 MiB (262,144 words = 1,048,576 bytes) | Mapped via `mmap()` to host user space at `SlaveBufferPtr` | `mmap()` failure raises fatal `perror("Mapping device")` | `life.h:77,91`, `test.c:256-266`, `ivory.c:151-159` |
| 9 | Memory Map | UX1200S Communication Area Allocation | Upper quarter of VME slave buffer dedicated to `EmbCommArea` and I/O queues | Base offset `0x000C0000` (786,432 bytes), size 261,888 bytes (`64KW - 256B`) | `EmbCommAreaPtr` pointer located at `SlaveBufferPtr + 0xC0000` | Size mismatch or pointer out-of-bounds raises error | `life.h:79-81`, `ivory.c:157-159` |
| 10 | Memory Map | VME Mailbox Register Mapping | 32-bit hardware command/reset mailbox on Merlin-II board | Physical VME address `0xfad00000`, size 4 bytes | Mapped via `mmap()` or `/dev/kmem` to `mailbox` pointer | Access failure falls back to direct `/dev/vme32d32` | `life.h:83,92`, `test.c:283-297`, `ivory.c:186-194` |
| 11 | Memory Map | VME Slave Trigger Area | Dedicated 64-word (256-byte) register block at top of slave buffer used to assert Ivory IRQ | Offset `0x000FFFC0` (comm area size = 261,888 bytes), size 256 bytes | Writing `0` to `*slave_trigger` asserts Ivory VME interrupt | Bogus trigger pointer logged if `< EmbCommAreaPtr` | `life.h:78-80`, `ivory.c:400`, `ivory_signal.c:217-224` |
| 12 | Memory Map | UX400S (Merlin-I) VME Geometry | 128 KiB VMEbus slave window for legacy Merlin-I hardware | Base `0xfadc0000`, size 128 KiB; comm area at offset `0x00010000` (65,536 bytes), size 65,280 bytes; mailbox at `0xfade0000` | Mapped via `mmap()` when `system_type == SystemTypeUX400S` | Probed via `peek()` on first/last words | `life.h:71-75,89-90`, `test.c:246-255`, `ivory.c:143-150` |
| 13 | Comm Area | Magic Identifier Handshake (`identifier`) | 32-bit endianness and liveness verification magic | `'DBME'` (`0x44424D45` / `"EMBD"` on Ivory) | Validates communication area synchronization | Non-matching identifier reports "Embedding communication area clobbered" and aborts | `embed.h:155-156`, `boot.c:125-129`, `test.c:320-322` |
| 14 | Comm Area | Version & Slot Verification | Protocol version number and guest-visible slot boundary | `version = 1`, `number_of_slots = 45` (`((Ptr)&pad0 - (Ptr)EmbCommAreaPtr) >> 2`) | Validates structure version compatibility between guest and host | Version mismatch (`version != 1`) terminates initialization | `embed.h:157,160`, `boot.c:125-129`, `test.c:392-393` |
| 15 | Comm Area | Host Personality Code (`system_type`) | Identifies joint host and guest hardware platform architecture | Enum `SystemTypeUX1200S = 01012` (Merlin-II on SunOS) or `SystemTypeUX400S = 01007` (Merlin-I on SunOS) | Written to Slot 2 of `EmbCommArea` | Mismatch against board detection causes driver reconfiguration | `embed.h:90-98`, `test.c:217-225`, `embinit.c:749` |
| 16 | Comm Area | FEP Status Bitfield (`fepstat` Word) | Slot 39 32-bit packed word reporting FEP running state, prompt readiness, errors, and cursor blink | Bits 31:12 pad, Bit 11 `fep_lisp_is_loaded`, Bit 10 `fep_error`, Bit 9 `fep_busy`, Bit 8 `fep_cursor`, Bits 7:0 `fep_status` | Status code: `HaltedFEPStatus` (255), `RunningFEPStatus` (0), `IdleFEPStatus` (1) | Error bit asserts upon FEP command syntax or execution failure | `embed.h:209-224`, `test.c:733-736`, `cold_x.c:710` |
| 17 | Comm Area | Buffer Segment Allocation | Dynamic allocation partitioning communication area between host, FEP, and guest | `host_buffer_start`, `host_buffer_size`, `fep_buffer_start`, `fep_buffer_size` (512 words = 2048 bytes), `guest_buffer_start`, `guest_buffer_size` | Contiguous memory ranges inside comm area buffer | Insufficient memory logs error and aborts | `embed.h:172-177`, `embinit.c:795-809` |
| 18 | Diagnostic | Direct Diagnostic Probing (`test-ivory`) | Diagnostic utility verifying slave buffer integrity, memory contention, and Boot ROM response | CLI arguments `-b` (buffer), `-i` (init), `-r` (remote), `-c` (continuous), `-h` (halt), `-t <model>` | Pass/fail summary statistics with failure percentages | Halts on first error if `-h` specified; catches `SIGBUS` during bus peeks | `test.c:43-63,1114-1227` |
| 19 | Diagnostic | Memory Pattern Testbench (`SlaveBufferTest`) | Memory test beating on slave buffer with byte (8), short (16), and long (32) transfers | Patterns: checkerboard (`0x55555555`), inverse checkerboard, walking bit, incrementing, decrementing | Verifies VME read/write byte ordering and address line stability | Logs address, expected value, read value, and reread value on miscompare | `test.c:434-723` |
| 20 | Diagnostic | Remote Contention Diagnostic (`DiagnosticPROM`) | Downloads embedded diagnostic PROM code into guest and tests concurrent memory contention | `diagnostic_prom[]` (SYS:IFEP;IVORY-DIAGNOSTIC-PROM), `struct contention_buffer` in `fep_buffer_start` | Host and guest concurrently read and write `share_0..3` buffer | Miscompare on either host or guest side raises test failure | `test.c:878-1087` |
| 21 | Diagnostic | Run Lights Progress Decoder | Decodes guest CPU 4-bit run lights into human-readable boot progress stages | `EmbCommAreaPtr->run_lights` (lower 4 bits 0x0..0xF) | 0xF: Initialize registers, 0xE: Initialize Stack Backing, 0xD: Build Initial Frame, 0xC: Load Device Prom, 0xB: Start Device Prom, 0xA: Initialize Interleave, 0x9: Initialize Memory, 0x8: Fatal Error | Reports state transitions to stderr | `test.c:735-736,778-784` |
| 22 | Cold Load | Display Output Queue Packet Format | Word-sized drawing and control packets transmitted from guest to host on `display_output_queue` | 32-bit command word: opcode in bits 31:24 (`command >> 24 & 0xFF`), parameters in bits 23:0 | Consumed by host to update screen buffer grid | Unsupported opcodes silently ignored | `symbolics_characters.h:88-106`, `cold_x.c:915-988` |
| 23 | Cold Load | Character Drawing Opcode (`clsoDrawChar` 0000L) | Renders single ASCII character at current cursor coordinates `(current_x, current_y)` | Opcode `0000L`, char code `command & 0xFF` | Places char into `screen_array[current_y]`, pads with spaces if needed, increments `current_x++` | Ignored if `current_x >= width` or `current_y >= height` | `symbolics_characters.h:90`, `cold_x.c:924-937` |
| 24 | Cold Load | Cursor Position Opcode (`clsoSetCursorpos` 0001L) | Updates text cursor coordinates | Opcode `0001L`, X in bits 11:0 (`command & 0xFFF`), Y in bits 23:12 (`(command >> 12) & 0xFFF`) | Sets `current_x = X`, `current_y = Y` | Coordinates clamped to screen bounds | `symbolics_characters.h:91`, `cold_x.c:939-941` |
| 25 | Cold Load | Clear Rest of Line Opcode (`clsoClearRestOfLine` 0002L) | Clears text characters from cursor to right edge of line | Opcode `0002L` | Sets `screen_array[current_y].length = current_x`, clears raster area | No-op if cursor already beyond line length | `symbolics_characters.h:92`, `cold_x.c:950-955` |
| 26 | Cold Load | Clear Rest of Window Opcode (`clsoClearRestOfWindow` 0003L) | Clears all text lines below cursor and falls through to clear rest of current line | Opcode `0003L` | Resets length to 0 for lines `current_y + 1 .. height - 1`, clears rest of current line | None | `symbolics_characters.h:93`, `cold_x.c:942-949` |
| 27 | Cold Load | Lozenged Character Opcode (`clsoLozengedChar` 0005L) | Renders special key name or character in visual lozenge frame | Opcode `0005L`, char code `command & 0xFF` | Renders character at `(current_x, current_y)` identically to `clsoDrawChar` | Same bounds clipping as `clsoDrawChar` | `symbolics_characters.h:95`, `cold_x.c:925-937` |
| 28 | Cold Load | Audible Bell Opcode (`clsoBeep` 0012L) | Rings host terminal or X11 bell | Opcode `0012L` (decimal 10 / octal 012) | Emits terminal bell (`\a` / `XBell`) | None | `symbolics_characters.h:96`, `cold_x.c:956-958` |
| 29 | Cold Load | Window Select / Deselect Opcodes | Host window focus and iconification control | `clsoSelect (0013L)`, `clsoDeselect (0014L)` | Raises and exposes window on select; iconifies window on deselect | None | `symbolics_characters.h:97-98`, `cold_x.c:959-987` |
| 30 | Cold Load | Command History Replay | Ring buffer of last 128 cold load commands allowing display reconstruction upon re-attach | `command_history[128]`, `command_history_index`, `command_history_wrapped_p` | Replays saved commands starting after first `clsoSetCursorpos` | Skips output until initial cursor position is known | `cold_x.c:871-896`, `embed.h:527-529` |
| 31 | Cold Load | FEP Progress Note & Progress Bar | Progress meter displayed at bottom of cold load window during world / boot file loading | `cls->string`, `string_length`, `progress_numerator`, `progress_denominator` | Displays text label and draws proportional progress bar: `(num * width) / denom` | None | `cold_x.c:771-842`, `embed.h:520-524` |
| 32 | Keyboard | Keyboard Input Queue Packet Format | Keystroke packets injected by host into guest `keyboard_input_queue` | Opcode `clsoInputChar (0200L)` in bits 31:24, modifiers in bits 23:12, key code in bits 7:0 | Consumed by FEP command loop reader | Queue overflow drops keystroke and sounds bell | `symbolics_characters.h:99,105`, `autoboot.c:90`, `cold_x.c:582-587` |
| 33 | Keyboard | Modifier Bitmask Protocol | Modifier keys packed into bits 23:12 of keyboard input packet | Bit 0 (`1`): Control, Bit 1 (`2`): Meta, Bit 2 (`4`): Super, Bit 3 (`8`): Hyper | Decoded by FEP command processor | None | `cold_x.c:546-550,582-584` |
| 34 | Keyboard | Resize Notification (`clsoSetSize` 0201L) | Host notifies guest of window geometry change | Opcode `clsoSetSize (0201L)` placed in `keyboard_input_queue` | Guest queries `display_width` and `display_height` in `EmbColdLoadChannel` | None | `symbolics_characters.h:100`, `cold_x.c:659` |
| 35 | Keyboard | Autoboot Flow Control & Prompt Detection | Flow control gating automated command injection | Host checks `fep_status == RunningFEPStatus`, `EmbQueueSpace > 0`, `!fep_error`, `!fep_busy` | Keystrokes injected only when FEP is idle at prompt; pauses when `fep_busy` is asserted | Returns error (-1) if `fep_error` becomes asserted | `autoboot.c:82-98` |
| 36 | Keyboard | Emergency Reset Keystroke | Keyboard shortcut triggering guest coprocessor reset | Key `SK_Function` with Control and Hyper bits (`(bits & 9) == 9`) | Invokes `EmbSendGuestReset()` via `IVORYRESET` ioctl | None | `cold_x.c:585-587` |
| 37 | Character | ASCII to Lisp Machine Character Translation | Bidirectional translation between Unix ASCII and Symbolics Lisp character codes | Table `ASCIItoLispMTranslations`: BS (010->0210), Tab (011->0211), LF (012->0215), FF (014->0214), CR (015->0212), DEL (0177->0207) | Translated character code | Untranslated codes pass through unchanged | `symbolics_characters.h:107-115`, `autoboot.c:105-130` |
| 38 | Character | Symbolics Special Control Key Codes | Enumeration of dedicated Symbolics keyboard control codes | `SK_Null` (0200), `SK_Suspend` (0201), `SK_Clear_Input` (0202), `SK_Function` (0204), `SK_Help` (0206), `SK_Rubout` (0207), `SK_Backspace` (0210), `SK_Tab` (0211), `SK_Line` (0212), `SK_Refresh` (0213), `SK_Page` (0214), `SK_Return` (0215), `SK_Abort` (0221), `SK_Resume` (0222), `SK_End` (0224), `SK_Square` (0225), `SK_Circle` (0226), `SK_Triangle` (0227), `SK_Scroll` (0232), `SK_Select` (0235), `SK_Network` (0236), `SK_Escape` (0237), `SK_Complete` (0240), `SK_Symbol_help` (0241) | Special character codes recognized by FEP and Genera | None | `symbolics_characters.h:61-87` |
| 39 | Character | Function Key (FK) Mapping | Maps X11/Sun keyboard function keys to Symbolics special keys | F1..F6, F9..F12 (and Shift variants) mapped via `fkmap` table to `SK_Select`, `SK_Network`, `SK_Function`, `SK_Resume`, `SK_Abort`, `SK_Scroll`, `SK_Clear_Input`, `SK_Complete`, `SK_Help`, etc. | Translated Symbolics key code | Unmapped function keys emit bell | `cold_x.c:166-192,558-561` |
| 40 | Life Support | Virtual Queue Architecture (`EmbQueue`) | Circular FIFO buffer with lock-free single-producer single-consumer semantics | `element_size`, `queue_size`, `put_index`, `take_index`, `signal`, `first_element[]` | `EmbQueueSpace`, `EmbQueueFilled`, `EmbQueuePut`, `EmbQueueTake`, multi-word/byte operations | Overflow blocks producer until consumer advances; underflow returns empty | `embed.h:347-369`, `ivory_embed.c:74-398` |
| 41 | Life Support | Empty-to-NonEmpty Signal Notification | Producer asserts interrupt signal when queue transitions from empty to having items | Queue put checks `original_put == take_index`; sends signal if true | Signals consumer process via `EmbSendSignal(ep, qp->signal)` | Null signal (-1) suppresses signal emission | `ivory_embed.c:123-125,151-153` |
| 42 | Life Support | Virtual Channel Threaded Linked List | Threaded linked list of all active device channels anchored at `EmbCommArea.channel_table` | `channel->type`, `channel->unit`, `channel->next` (offset pointer `EmbPtr`, terminated by `NullEmbPtr = -1`) | Traversed by host and guest to discover Disk, Net, ColdLoad, HostFile, Message, and RPC channels | Invalid pointer terminates traversal | `embed.h:373-392`, `boot.c:362-373`, `map.c:404-458` |
| 43 | Life Support | Disk Channel Protocol (`EmbDiskChannel`) | Virtual disk interface for page-level transfers (1280 bytes/page) | `command_queue` (Guest->Host), `status_queue` (Host->Guest), `number_of_pages` | `EmbDiskQueueElement`: `ReadCmd` (1), `WriteCmd` (2), `ResetCmd` (3), `InitializeCmd` (4); status `WonStatus` (1), `LostStatus` (2) | `LostStatus` returns error code | `embed.h:394-451`, `ivory_reset.c:143-158` |
| 44 | Life Support | Network Channel Protocol (`EmbNetChannel`) | Virtual Ethernet interface passing raw packets up to 1514 bytes | Queues: `xmit_guest_to_host`, `xmit_host_to_guest`, `recv_guest_to_host`, `recv_host_to_guest`; hardware MAC address; status flags (`guest_ready`, `host_ready`) | Bidirectional frame forwarding between guest Chaosnet/IP and Sun host network | Dropped packets recorded in `if_dropped` counter | `embed.h:456-503`, `ivory_reset.c:160-177` |
| 45 | Life Support | Host File Channel Protocol (`EmbHostFileChannel`) | Direct host filesystem access from FEP | `command_queue`, `reply_queue`, commands: `Open` (3), `Close` (4), `ReadData` (5), `WriteData` (6), `ReadDirectory` (7) | File transfer buffers, directory property entries | Error codes: `FileNotFound` (9), `EOF` (10), `IOError` (11), etc. | `embed.h:599-701`, `ivory_reset.c:207-215` |
| 46 | Firmware | Solstice Device PROM Container Format | Authentic Sun-UX device PROM image format (`solstice-device.prom`) | Header: ASCII `"IFEP promE"` (10 bytes = 2 words), total size 92,322 bytes = 18,464 words * 5 bytes + 2 trailing padding bytes | Loaded into Boot ROM window `0o777400000` .. `0o777444037` | Decode error if file truncated or magic missing | `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`, `config.c:95-103` |
| 47 | Firmware | Solstice Cold Boot Reset Vector | CPU entry point stored at offset 0x40 (0o100) of `solstice-device.prom` | Word at `0o777400100`: tag `0o34` (`CompiledFunction`), cdr `0` (`CdrNext`), payload `0x00f88e40` | Jumps to word offset `0x8e40` (36,416 words = `0o777507100`) inside mapped IFEP-Kernel | Halts if reset vector corrupted or target not executable | `genera-original/sun/sun-ux-support/ifep/solstice-device.prom`, `test.c:833-844` |
| 48 | Firmware | IFEP-Kernel Boundary & Memory Overlay | Operating system kernel overlay mapping in RAM above Device PROM boundary | `IFEP-Kernel` (49,019 words) mapped starting at `0o777444040` (`BOOT_ROM_BASE + 18464`) up to `0o777603332` | Enables seamless call dispatch from `solstice-device.prom` reset vector (`0o777507100`) into kernel code | Unmapped address raises bus fault | `docs/reference/macivory/fep/IFEP-Kernel`, `AGENTS.md` |

---

## Edge Cases

| # | Feature | Input | Observed Behavior |
|---|---------|-------|-------------------|
| 1 | Character Translation | Input character is Newline (`'\n'` / ASCII 10 / 0x0A) | Translated to `SK_Return` (`0215` / decimal 141), NOT `SK_Line` (`0212`). In Symbolics Lisp systems, Return terminates command input lines. |
| 2 | Character Translation | Input character is Carriage Return (`'\r'` / ASCII 13 / 0x0D) | Translated to `SK_Line` (`0212` / decimal 138), preserving distinct newline vs return semantics. |
| 3 | Character Translation | Input character is Delete / Rubout (ASCII 127 / 0x7F) | Translated to `SK_Rubout` (`0207` / decimal 135) to perform backward character deletion in FEP command reader. |
| 4 | Character Translation | Input character is standard printable ASCII (32..126) | Passes through untranslated as character code equals ASCII code (`return(ch)`). |
| 5 | Firmware Reset Vector | Solstice Device PROM reset vector at `0o777400100` (`0x00f88e40`) | Payload is in canonical unswapped 32-bit format. Applying 16-bit bus byte-swapping (as used on physical EPROM dumps `rom.dump`) turns `0x8e40` into `0x408e`, pointing to illegal memory and crashing CPU. Unswapped format MUST be preserved. |
| 6 | Firmware Memory Bounds | `solstice-device.prom` binary size is 92,322 bytes | File contains 18,464 words (`92320 / 5`) plus 2 trailing padding bytes (`92322 % 5 = 2`). Decoders must truncate the 2 padding bytes without error. The kernel overlay base MUST be `0o777400000 + 18464 = 0o777444040` (NOT MacIvory's `0o777441340`). |
| 7 | Firmware Call Target | Reset vector target `0x00f88e40` (word 36,416) | Target address is beyond the 18,464 words of `solstice-device.prom`. It resolves to word offset `36,416 - 18,464 = 17,952` inside the contiguous `IFEP-Kernel` overlay. |
| 8 | Cold Load Drawing | Display opcode `clsoClearRestOfWindow` (0003L) | Clears screen array lines from `current_y + 1` down to `height - 1`, and then deliberately falls through into `clsoClearRestOfLine` to clear characters from `current_x` to right edge of current line. |
| 9 | Cold Load Drawing | Display opcode `clsoSetCursorpos` (0001L) with coordinate bits | X coordinate is extracted from bits 11:0 (`command & 0xFFF`) and Y coordinate from bits 23:12 (`(command >> 12) & 0xFFF`), NOT 16-bit halfwords. |
| 10 | Cold Load Drawing | Display opcode `clsoLozengedChar` (0005L) | Handled identically to `clsoDrawChar` in text console mode: stores character in `screen_array[current_y]` and increments `current_x++`. |
| 11 | Cold Load Drawing | Drawing past line length (`current_x >= screen_array[current_y].length`) | Line buffer is dynamically extended and padded with space characters (`' '`) up to `current_x`, setting length to `current_x + 1`. |
| 12 | Cold Load History | Replaying history buffer on display reconnect (`replay_command_history`) | Commands are discarded and suppressed until the first `clsoSetCursorpos` opcode is encountered in the ring buffer, ensuring characters are never rendered at arbitrary coordinates. |
| 13 | Autoboot Input Flow Control | Host attempting to inject keystrokes while FEP is executing command (`fep_busy == 1`) | Keystroke injection is suspended; host loops/sleeps until `!fep_busy && !fep_error && fep_status == RunningFEPStatus`. Premature injection causes lost keystrokes or input buffer corruption. |
| 14 | Autoboot Prompt Detection | FEP completes command execution and displays prompt (`FEP> `) | FEP driver clears `fep_busy = 0` and `fep_error = 0`. The transition to `!fep_busy` is the authoritative signal that the prompt is active and ready for input. |
| 15 | Queue Capacity Math | Queue with `queue_size = N` elements | Usable space is `N - 1` elements (`put == take` indicates empty; `(put + 1) % N == take` indicates full). Capacity calculation is `(take > put) ? (take - put - 1) : (take - put - 1 + N)`. |
| 16 | Queue Signaling | Enqueueing element into queue when `put == take` (empty queue) | Empty-to-non-empty transition condition triggers `EmbSendSignal(ep, qp->signal)`. Subsequent enqueues while queue remains non-empty do NOT re-trigger the signal. |
| 17 | Queue Null Signal | Queue initialized with `signal = -1` | Signaling is suppressed entirely; channel relies on periodic polling or `select()`. |
| 18 | Comm Area Boundary | Field access beyond Slot 44 (`number_of_slots = 45`) | Slots from `pad0` (Slot 45) onwards are host-private Unix structures (`SignalHandler`, `device_prom_reset_request_count`, etc.) and are inaccessible to guest Ivory CPU instructions. |
| 19 | VME Mailbox Pulse | Writing `MERLIN_VME_MAILBOX_INIT` (2) or `RESET` (1) | Host must hold mailbox register high for at least 1 millisecond (`DELAY(1000)` / `usleep(1000)`) before clearing back to 0, allowing board hardware sequencer to latch the reset. |
| 20 | VME Interrupt Trigger | Asserting host-to-guest signal to wake Ivory CPU | Host sets bit in `host_to_guest_signals` and writes `0` to `*ep->slave_trigger` (located in the top 64 words of the slave buffer). This asserts a VME interrupt line to Ivory register `#x0A00000C`. |
| 21 | Diagnostic Direct Access | Sun host kernel driver `/dev/ivory` unavailable or unconfigured | `test.c` falls back to raw VME bus device `/dev/vme32d32`, probing slave buffer and mailbox at hardware addresses `0xfac00000` / `0xfad00000` using `peek()` with `SIGBUS` exception recovery. |
| 22 | Emergency Reset Key | Keystroke with code `SK_Function` and modifier bits `(bits & 9) == 9` | Recognized as Ctrl-Hyper-Function; triggers immediate hardware reset pulse via `EmbSendGuestReset()`. |

---

## Low-Level Architectural Constants & Data Structures Reference

### 1. Host Personalities & System Types (`enum system_type` in `embed.h`)
```c
enum system_type {
  SystemTypeUX400G  = 01003, /* SGI Iris with Merlin-I board */
  SystemTypeXL400   = 01004, /* Standalone Merlin-I system */
  SystemTypeMacIvory= 01006, /* Macintosh II running MacOS with Ivory board */
  SystemTypeUX400S  = 01007, /* Sun-3 or Sun-4 running SunOS with Merlin-I board */
  SystemTypeXL1200  = 01011, /* Standalone Merlin-II system */
  SystemTypeUX1200S = 01012, /* Sun-3 or Sun-4 running SunOS with Merlin-II board (Solstice) */
  SystemTypeUX1200G = 01013, /* SGI Iris with Merlin-II board */
  SystemTypeMacIvory3 = 01014, /* Macintosh Model 3 coprocessor card */
  SystemTypeNXP1000 = 01015, /* Domino standalone rackmount server */
  SystemTypeVLM     = 01016, /* Virtual Lisp Machine */
};
```

### 2. Reset Requests (`enum ResetRequest` in `embed.h`)
```c
enum ResetRequest {
  AreYouThereResetRequest = -4, /* NOOP to verify life support is alive */
  BootResetRequest        = -3, /* Boot ROM reset: rewind Device-PROM */
  DevicePROMResetRequest  = -2, /* Request next fep_buffer_size words of PROM */
  FEPResetRequest         = -1, /* Issued by FEP: reset channels without full memory wipe */
  NoResetRequest          =  0, /* Quiescent normal state */
  LispResetRequest        =  1, /* Issued by Genera Lisp: full reset and restart */
};
```

### 3. FEP Status Codes (`fep_status` in `embed.h`)
```c
#define HaltedFEPStatus   255 /* FEP halted / SPY active / pre-boot */
#define RunningFEPStatus    0 /* FEP command loop active */
#define IdleFEPStatus       1 /* FEP idle / Genera Lisp running */
```

### 4. FEP Status Bitfield (`fepstat` in `embed.h`)
```c
union {
  long fepstat_word;
  struct {
    int fepstat_pad:20,          /* Bits 31:12 */
        fepstat_lisp_is_loaded:1,/* Bit 11: Set if Lisp image is resident */
        fepstat_error:1,         /* Bit 10: Set when FEP command encounters error */
        fepstat_busy:1,          /* Bit 9:  Set when FEP is executing command */
        fepstat_cursor:1,        /* Bit 8:  Toggled when FEP cursor should blink */
        fepstat_status:8;        /* Bits 7:0: Status code (0=Running, 255=Halted) */
  } bits;
} fepstat;
```

### 5. Guest Status Codes (`enum GuestStatus` in `embed.h`)
```c
enum GuestStatus {
  NonexistentGuestStatus   = -2, /* No guest hardware present */
  BrokenGuestStatus        = -1, /* Initialization failed */
  UninitializedGuestStatus =  0, /* Hardware not initialized yet */
  InitializingGuestStatus  =  1, /* Hardware initializing */
  InitializedGuestStatus   =  2, /* Hardware initialized, IFEP loaded */
  StartedGuestStatus       =  3, /* Machine running in IFEP */
  CrashedGuestStatus       =  4, /* Guest crashed back to IFEP */
  RunningGuestStatus       =  5, /* Genera Lisp running normally */
};
```

### 6. Cold Load Drawing Opcodes (`symbolics_characters.h`)
```c
#define clsoDrawChar               0000L /* Draw ASCII char & advance cursor */
#define clsoSetCursorpos           0001L /* Set cursor X (bits 11:0) and Y (bits 23:12) */
#define clsoClearRestOfLine        0002L /* Clear line from cursor to right edge */
#define clsoClearRestOfWindow      0003L /* Clear lines below cursor and rest of line */
#define clsoDisplayLozengedString  0004L /* Display lozenged string */
#define clsoLozengedChar           0005L /* Display char in lozenge frame */
#define clsoBeep                   0012L /* Ring terminal bell */
#define clsoSelect                 0013L /* Raise window & ring bell */
#define clsoDeselect               0014L /* Iconify window */
#define clsoInputChar              0200L /* Keystroke input from host to guest */
#define clsoSetSize                0201L /* Window resize notification */

#define clOpCode(op) (((op) >> 24) & 0xff)
#define clOpBits(op) (((op) >> 12) & 0xfff)
#define clOpChar(op) ((op) & 0xff)
#define clMakeOp(code,bits,char) (((code)<<24) | ((unsigned long)(bits)<<12) | ((unsigned long)(char) & 0xff))
```

### 7. Symbolics Special Characters & Translation Table (`symbolics_characters.h`)
```c
#define SK_Null         0200
#define SK_Suspend      0201
#define SK_Clear_Input  0202
#define SK_Function     0204
#define SK_Help         0206
#define SK_Rubout       0207
#define SK_Backspace    0210
#define SK_Tab          0211
#define SK_Line         0212
#define SK_Refresh      0213
#define SK_Page         0214
#define SK_Return       0215
#define SK_Abort        0221
#define SK_Resume       0222
#define SK_End          0224
#define SK_Square       0225
#define SK_Circle       0226
#define SK_Triangle     0227
#define SK_Scroll       0232
#define SK_Select       0235
#define SK_Network      0236
#define SK_Escape       0237
#define SK_Complete     0240
#define SK_Symbol_help  0241

#define ASCIItoLispMTranslations { \
  0010, 0210, /* ASCII BS  -> SK_Backspace (136) */ \
  0011, 0211, /* ASCII HT  -> SK_Tab (137) */ \
  0012, 0215, /* ASCII LF  -> SK_Return (141) [ENTER] */ \
  0014, 0214, /* ASCII FF  -> SK_Page (140) */ \
  0015, 0212, /* ASCII CR  -> SK_Line (138) */ \
  0177, 0207  /* ASCII DEL -> SK_Rubout (135) */ \
}
```

### 8. VME Memory & Control Constants (`life.h`)
```c
/* Merlin-II / UX1200S */
#define MERLIN_II_VME_SLAVE_BUFFER_BASE 0xfac00000
#define MERLIN_II_VME_MAILBOX_ADDRESS   0xfad00000
#define MERLIN_II_VME_SLAVE_BUFFER_SIZE (256 * 1024 * sizeof(long)) /* 1 MiB */
#define MERLIN_II_VME_SLAVE_TRIGGER_SIZE (64 * sizeof(long))        /* 256 bytes */
#define MERLIN_II_VME_COMM_AREA_SIZE    ((64 * 1024 * sizeof(long)) - MERLIN_II_VME_SLAVE_TRIGGER_SIZE) /* 261,888 B */
#define MERLIN_II_VME_COMM_AREA_BASE    (MERLIN_II_VME_SLAVE_BUFFER_SIZE - MERLIN_II_VME_COMM_AREA_SIZE - MERLIN_II_VME_SLAVE_TRIGGER_SIZE) /* 786,432 B = 0xC0000 */
#define MERLIN_II_VME_MMAP_SIZE         (MERLIN_II_VME_COMM_AREA_SIZE + MERLIN_II_VME_SLAVE_TRIGGER_SIZE) /* 262,144 B */

/* Merlin-I / UX400S */
#define MERLIN_VME_SLAVE_BUFFER_BASE    0xfadc0000
#define MERLIN_VME_MAILBOX_ADDRESS      0xfade0000
#define MERLIN_VME_SLAVE_BUFFER_SIZE    (32 * 1024 * sizeof(long))  /* 128 KiB */
#define MERLIN_VME_SLAVE_TRIGGER_SIZE   (64 * sizeof(long))         /* 256 bytes */
#define MERLIN_VME_COMM_AREA_SIZE       ((16 * 1024 * sizeof(long)) - MERLIN_VME_SLAVE_TRIGGER_SIZE) /* 65,280 B */
#define MERLIN_VME_COMM_AREA_BASE       (MERLIN_VME_SLAVE_BUFFER_SIZE - MERLIN_VME_COMM_AREA_SIZE - MERLIN_VME_SLAVE_TRIGGER_SIZE) /* 65,536 B = 0x10000 */
#define MERLIN_VME_MMAP_SIZE            (MERLIN_VME_COMM_AREA_SIZE + MERLIN_VME_SLAVE_TRIGGER_SIZE) /* 65,536 B */

/* Mailbox Commands */
#define MERLIN_VME_MAILBOX_SIZE         sizeof(long)
#define MERLIN_VME_MAILBOX_RESET        1
#define MERLIN_VME_MAILBOX_INIT         2
```

### 9. Signal Bitmask Flags (`embed.h` / `signal.rs`)
```c
#define ColdLoadInputSignal   0x00000001 /* Bit 0: Keystroke available */
#define ColdLoadOutputSignal  0x00000002 /* Bit 1: Display draw command available */
#define ConsoleInputSignal    0x00000004 /* Bit 2: X11/Console input available */
#define ConsoleOutputSignal   0x00000008 /* Bit 3: X11/Console draw command ready */
#define DiskSignal            0x00000010 /* Bit 4: Disk I/O command / completion */
#define HostFileSignal        0x00000020 /* Bit 5: Host file system command / reply */
#define NetworkSignal         0x00000040 /* Bit 6: Network frame transmit / receive */
#define CommandSignal         0x00000080 /* Bit 7: RPC command / reply */
```
