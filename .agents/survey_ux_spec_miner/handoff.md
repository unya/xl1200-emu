# Handoff Report: Sun-UX Life Support Specification Mining

## 1. Observation

Direct code observations from canonical source files in `genera-original/sun/sun-ux-support/`:

1. **Hardware Reset & Mailbox Opcodes (`ivory.c:430-451`, `life.h:83-86`)**:
   - In `ivory.c`:
     ```c
     case IVORYINIT:
       *(long *) reg = MERLIN_VME_MAILBOX_INIT; // MERLIN_VME_MAILBOX_INIT = 2
       break;
     case IVORYRESET:
       *(long *) reg = MERLIN_VME_MAILBOX_RESET; // MERLIN_VME_MAILBOX_RESET = 1
       break;
     ...
     DELAY(1000);
     *(long *) reg = 0;
     ```
   - In `life.h`:
     ```c
     #define MERLIN_II_VME_SLAVE_BUFFER_BASE 0xfac00000
     #define MERLIN_II_VME_MAILBOX_ADDRESS   0xfad00000
     #define MERLIN_II_VME_SLAVE_BUFFER_SIZE (256 * 1024 * sizeof(long)) /* 1 MiB */
     #define MERLIN_II_VME_COMM_AREA_BASE    (MERLIN_II_VME_SLAVE_BUFFER_SIZE - MERLIN_II_VME_COMM_AREA_SIZE - MERLIN_II_VME_SLAVE_TRIGGER_SIZE) /* 786,432 B = 0xC0000 */
     #define MERLIN_II_VME_COMM_AREA_SIZE    ((64 * 1024 * sizeof(long)) - MERLIN_II_VME_SLAVE_TRIGGER_SIZE) /* 261,888 B */
     ```

2. **Boot Sequence & Reset Request Tracking (`boot.c:160-190`, `ivory_life.c:229-267`)**:
   - `boot.c`:
     ```c
     reset_request_count = EmbCommAreaPtr->device_prom_reset_request_count;
     if (ioctl(ivory_fd, IVORYINIT, 0) == -1) return(-1);
     for (j = 0; j < 20; j++) {
       if (j) usleep(250000);
       if (EmbCommAreaPtr->device_prom_reset_request_count != reset_request_count) {
         done = 1; break;
       }
     }
     ```
   - In `ivory_life.c`:
     ```c
     case BootResetRequest:
       if (device_prom_rewind(EmbCommAreaPtr, unit) == 0) {
         EmbCommAreaPtr->reset_request = NoResetRequest;
         EmbCommAreaPtr->device_prom_reset_request_count++;
       }
       break;
     case DevicePROMResetRequest:
       if (device_prom_read(EmbCommAreaPtr, unit) == 0) {
         EmbCommAreaPtr->reset_request = NoResetRequest;
         EmbCommAreaPtr->device_prom_reset_request_count++;
       }
       break;
     ```

3. **Autoboot Keystroke Injection & Flow Control (`autoboot.c:82-93`, `symbolics_characters.h:99-106`)**:
   - In `autoboot.c`:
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

4. **Character Translation Table (`symbolics_characters.h:109-114`)**:
   - Verbatim translation pairs:
     ```c
     #define ASCIItoLispMTranslations { 0010, 0210, \
                                        0011, 0211, \
                                        0012, 0215, \
                                        0014, 0214, \
                                        0015, 0212, \
                                        0177, 0207 }
     ```
   - `0012` (0x0A, LF / '\n') maps to `0215` (`SK_Return`).
   - `0015` (0x0D, CR / '\r') maps to `0212` (`SK_Line`).

5. **Cold Load Drawing Opcodes (`cold_x.c:915-988`, `symbolics_characters.h:90-101`)**:
   - `clsoDrawChar` (0000L), `clsoSetCursorpos` (0001L, X in `<11:0>`, Y in `<23:12>`), `clsoClearRestOfLine` (0002L), `clsoClearRestOfWindow` (0003L, clears lower lines, falls through to clear rest of line), `clsoLozengedChar` (0005L), `clsoBeep` (0012L).

6. **Solstice Device PROM Format (`solstice-device.prom`)**:
   - File size: 92,322 bytes = 18,464 words * 5 bytes + 2 trailing padding bytes.
   - Header: `"IFEP promE"` (10 bytes = 2 words).
   - Reset vector at word offset 0x40 (`0o100` = `0o777400100`):
     - CDR = 0 (`CdrNext`), Tag = `0o34` (`CompiledFunction`), Payload = `0x00f88e40`.
     - Entry point offset: `0x8e40` = 36,416 words = `0o777507100`.
     - Maps into `IFEP-Kernel` overlay at word `36,416 - 18,464 = 17,952`.

---

## 2. Logic Chain

1. **System Type & Board Personality**:
   - From Observation 1 & `embed.h:90-98`, `SystemTypeUX1200S` is octal `01012` (decimal 522). This represents a Merlin-II board operating under SunOS on a Sun-3 or Sun-4 host.
   - The shared memory communication area (`EmbCommArea`) must be instantiated with `ep->system_type = SystemTypeUX1200S` (`0o1012`) and `identifier = 'DBME'` (`0x44424D45`).

2. **Memory Map & Kernel Seam Boundaries**:
   - From Observation 6, `solstice-device.prom` contains 18,464 words, compared to MacIvory's 17,120 words.
   - Therefore, the Boot ROM window `0o777400000` hosts words 0..18,463 of `solstice-device.prom`.
   - The RAM overlay for `IFEP-Kernel` (49,019 words) must start immediately at `0o777400000 + 18464 = 0o777444040` (`KERNEL_RAM_BASE`), spanning up to `0o777603332`.
   - Because the reset vector at `0o777400100` points to `0x00f88e40` (word 36,416 = `0o777507100`), this entry point lands cleanly inside the mapped `IFEP-Kernel` overlay (`36416 - 18464 = 17952`).
   - From Observation 6 and `AGENTS.md`, this is an extracted PROM image in canonical unswapped format. Bus byte-swapping must NOT be applied to this vector.

3. **Reset Handshake & Progression Tracking**:
   - From Observation 2, the SunOS boot sequence monitors cold boot progress not by reading string buffers, but by asserting `IVORYINIT` (Mailbox code 2) and sensing increments to `EmbCommAreaPtr->device_prom_reset_request_count`.
   - Each time the guest Boot ROM or Device PROM requires firmware servicing (`BootResetRequest = -3` or `DevicePROMResetRequest = -2`), the host increments this counter and clears `reset_request` to `NoResetRequest (0)`.
   - When the FEP finishes PROM initialization and enters its operating kernel, it transitions `fep_status` from `HaltedFEPStatus (255)` to `RunningFEPStatus (0)`.

4. **Console Rendering & Input Synchronization**:
   - From Observations 3 & 5, communication with the FEP cold load console requires:
     - Reading drawing opcodes (`clsoDrawChar`, `clsoSetCursorpos`, `clsoClearRestOfLine`, `clsoClearRestOfWindow`) from `display_output_queue` (Queue capacity: 50 words).
     - Injecting keystrokes into `keyboard_input_queue` (Queue capacity: 100 words) using `clMakeOp(clsoInputChar, modifiers, key)`.
     - Enforcing flow control: checking `fep_status == RunningFEPStatus && !fep_busy && !fep_error`.
     - Applying `ASCIItoLispM` translation: especially newline `'\n'` (ASCII 10) -> `SK_Return` (0215).

---

## 3. Caveats

- **Network and Disk DMA Channels**: The focus of this specification mining task is on the coprocessor boot sequence, firmware mapping, diagnostic probing (`test.c`), and cold load console/keyboard streaming (`autoboot.c`, `cold_x.c`). Disk channel (`EmbDiskChannel`) and network channel (`EmbNetChannel`) structures were documented, but low-level SCSI driver and SunOS STREAMS packet queues were not analyzed in detail.
- **X11 vs Headless Terminal Rendering**: `cold_x.c` implements X11 graphics rendering for lozenged strings, run bar icons, and bitmapped fonts (`genera-cptfont.xbm`). For headless emulator execution (`--no-gui`), the ASCII terminal grid emulation models the character operations (`clsoDrawChar`, `clsoSetCursorpos`, `clsoClearRestOfLine`, `clsoClearRestOfWindow`) while ignoring graphical X11 pixmap calls.

---

## 4. Conclusion

The Sun-UX life support implementation provides a complete, self-contained specification for booting and interacting with the Symbolics UX1200 coprocessor:
1. **Firmware Loading**: Load `solstice-device.prom` (18,464 words) at `0o777400000` and `IFEP-Kernel` (49,019 words) at `0o777444040`.
2. **Life Support Setup**: Initialize `EmbCommArea` with `SystemTypeUX1200S` (`0o1012`), `'DBME'` identifier (`0x44424D45`), `version = 1`, and `number_of_slots = 45`.
3. **Diagnostic Probing**: Implement test harness based on `test.c` checking `IVORYINIT` mailbox pulses, `device_prom_reset_request_count` transitions, and `fep_status == RunningFEPStatus`.
4. **Console & Keystroke Protocol**: Stream display opcodes (`clsoDrawChar`, `clsoSetCursorpos`, etc.) and inject `ASCIItoLispM`-translated keystrokes gated by `!fep_busy && !fep_error`.

All findings, constants, and structures have been documented in `/home/pl/projects/ivory/.agents/survey_ux_spec_miner/spec_report.md`.

---

## 5. Verification Method

To independently verify the observations and specifications documented in this report:

1. **Verify Header and Vector Offsets in Solstice Device PROM**:
   ```bash
   python3 -c '
   d = open("genera-original/sun/sun-ux-support/ifep/solstice-device.prom", "rb").read()
   print("Length:", len(d), "Words:", len(d)//5)
   offset = 64 * 5 # word 0x40 (0o100)
   b0, b1, tag, b3, b4 = d[offset:offset+5]
   print("Reset vector word:", hex((b0<<24)|(b1<<16)|(b3<<8)|b4), "Tag:", oct(tag & 0x3F))
   '
   ```
   - Expected Output: `Length: 92322 Words: 18464`, `Reset vector word: 0xf88e40 Tag: 0o34`.

2. **Inspect Source File Headers & Structure Definitions**:
   - Check `genera-original/sun/sun-ux-support/src/symbolics_characters.h` lines 88-115 for `clsoDrawChar` (0000L), `clsoInputChar` (0200L), and `ASCIItoLispMTranslations`.
   - Check `genera-original/sun/sun-ux-support/src/life.h` lines 77-93 for `MERLIN_II_VME_SLAVE_BUFFER_BASE` (`0xfac00000`), `MERLIN_II_VME_MAILBOX_ADDRESS` (`0xfad00000`), and `MERLIN_VME_MAILBOX_INIT` (`2`).
   - Check `genera-original/sun/sun-ux-support/src/autoboot.c` lines 82-93 for flow control gating on `!fep_busy && !fep_error`.
   - Check `genera-original/sun/sun-ux-support/src/test.c` lines 745-789 for `send_init()` and `InitTest()`.

3. **Workspace Test Suite Health**:
   ```bash
   nix develop --command cargo test --workspace
   ```
