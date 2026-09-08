# Handoff Report: Milestone 3 Explorer 1 (Cold Load Protocol & Spec Mining)

## 1. Observation
1. **Opcode Constants & Packing**:
   - `genera-original/sun/sun-ux-support/src/symbolics_characters.h` lines 90-105:
     ```c
     #define  clsoDrawChar		    0000L
     #define  clsoSetCursorpos	    0001L
     #define  clsoClearRestOfLine	    0002L
     #define  clsoClearRestOfWindow	    0003L
     #define  clsoDisplayLozengedString  0004L
     #define  clsoLozengedChar	    0005L
     #define  clsoBeep		    0012L
     #define  clsoSelect		    0013L
     #define  clsoDeselect		    0014L
     #define  clsoInputChar		    0200L
     #define  clsoSetSize		    0201L

     #define clOpCode(op) ((op)>>24 & 0xff)
     #define clOpBits(op) ((op)>>12 & 0xfff)
     #define clOpChar(op) ((op) & 0xff)
     #define clMakeOp(code,bits,char) (((code)<<24) | ((unsigned long)bits<<12) | (unsigned long)char & 0xff)
     ```
   - `genera-original/sun/sun-ux-support/src/cold_x.c` line 922:
     ```c
     operator = (command>>24) & 0xff;
     ```
2. **Cursor Positioning Packing & Window Metrics**:
   - `genera-original/sun/sun-ux-support/src/cold_x.c` lines 938-941:
     ```c
     case clsoSetCursorpos:
       current_x = command & 0xfff;
       current_y = (command>>12) & 0xfff;
       break;
     ```
   - `genera-original/sun/sun-ux-support/src/cold_x.c` lines 646-649:
     ```c
     cold_channel->character_width = 1;
     cold_channel->line_height = 1;
     cold_channel->display_width = new_width;
     cold_channel->display_height = new_height;
     ```
   - `genera-original/sys.sct/netboot/cold-load-stream.lisp` line 61:
     ```lisp
     (cls-output si:*cold-load-op-set-cursorpos* (dpb y (byte 12. 12.) x))
     ```
3. **Keyboard Modifier Packing**:
   - `genera-original/sun/sun-ux-support/src/cold_x.c` lines 546-549, 582-583:
     ```c
     if (event.xkey.state & ControlMask) bits |= 1;
     if (event.xkey.state & meta_mask) bits |= 2;
     if (event.xkey.state & super_mask) bits |= 4;
     if (event.xkey.state & hyper_mask) bits |= 8;
     ...
     EmbQueuePutWord (keyboard_queue, (clsoInputChar<<24) |
                      ((unsigned long)bits<<12) | (unsigned long)key);
     ```
4. **Authoritative Character Translation Table**:
   - `genera-original/sun/sun-ux-support/src/symbolics_characters.h` lines 109-114:
     ```c
     #define ASCIItoLispMTranslations { 0010, 0210, \
                                        0011, 0211, \
                                        0012, 0215, \
                                        0014, 0214, \
                                        0015, 0212, \
                                        0177, 0207 }
     ```
   - In `autoboot.c` lines 90-93:
     ```c
     EmbQueuePutWord(keyboard_input_queue, clMakeOp(clsoInputChar, 0, ASCIItoLispM(ch)));
     if (ch == '\n')
       return(0);
     ```
5. **Autoboot Prompt Gating & FEP Status**:
   - `genera-original/sun/sun-ux-support/src/autoboot.c` lines 82-85:
     ```c
     while (EmbCommAreaPtr->fep_status == RunningFEPStatus &&
            EmbQueueSpace(keyboard_input_queue) &&
            !EmbCommAreaPtr->fep_error &&
            !EmbCommAreaPtr->fep_busy) {
     ```
   - `genera-original/sun/sun-ux-support/src/embed.h` lines 209-224:
     ```c
     union {
       long fepstat_word;
       struct {
         int fepstat_pad:20,
             fepstat_lisp_is_loaded:1,
             fepstat_error:1,
             fepstat_busy:1,
             fepstat_cursor:1,
             fepstat_status:8;
       } bits;
     } fepstat;
     ```
   - `genera-original/sun/sun-ux-support/src/genera.c` lines 563-575:
     ```c
     if (ivory_fd > 0 && FD_ISSET(ivory_fd, &write) && !EmbCommAreaPtr->fep_busy) {
       if (junk = manage_autoboot_input(autoboot_fp)) {
         FD_CLR(ivory_fd, &write_master);
         fclose(autoboot_fp);
         if (junk < 0)
           fprintf(stderr, "Error during autoboot\n");
         else if (EmbCommAreaPtr->fep_status != IdleFEPStatus)
           fprintf(stderr, "Autoboot file has finished, but Lisp isn't running\n");
       }
     }
     ```

## 2. Logic Chain
1. *From Observation 1*: `symbolics_characters.h` and `cold_x.c` establish that all Cold Load 32-bit packet words pack the 8-bit opcode in `<31:24>` (`(word >> 24) & 0xFF`). The constants are identical across Sun-UX C, MacIvory C, and Genera Lisp.
2. *From Observation 2*: For `clsoSetCursorpos`, bits `<11:0>` contain `x` and bits `<23:12>` contain `y`. In Sun-UX terminal mode (`cold_x.c`), character dimensions are normalized to `1x1` pixels, meaning coordinate values are directly in character cell columns and rows.
3. *From Observation 3*: Keyboard input packets combine `clsoInputChar` (0200L, 0x80) in `<31:24>`, modifier bits (Control=1, Meta=2, Super=4, Hyper=8) shifted by 12 (`bits << 12`), and key code in `<11:0>`.
4. *From Observation 4*: The authoritative `ASCIItoLispMTranslations` table in Sun-UX specifies that Unix newline `\n` (0012 octal = 0x0A) maps to `SK_Return` (0215 octal = 141 dec = 0x8D), while `\r` (0015 octal = 0x0D) maps to `SK_Line` (0212 octal = 138 dec = 0x8A), and DEL (0177 octal = 0x7F) maps to `SK_Rubout` (0207 octal = 135 dec = 0x87). In `cold_load.rs`, `\n` and `\r` were previously swapped (or conflated), and DEL was mapped to `0o177` instead of `0o207`.
5. *From Observation 5*: `autoboot.c` and `genera.c` demonstrate that automated command execution operates on line boundaries: commands are sent character-by-character until `\n` is encountered, which triggers a yield to the host loop. Before sending the next line, the host asserts `fep_status == RunningFEPStatus && !fep_busy && !fep_error`. When Lisp boots, `fep_status` becomes `IdleFEPStatus` (1).

## 3. Caveats
- No caveats regarding the packet layout, opcode values, character translations, or prompt detection conditions; all are verbatim ground truth in distributed Sun-UX C headers and implementations.
- X11 keysym translation (`coldmap`) is specific to GUI mode (`cold_x.c`), whereas headless/autoboot mode (`autoboot.c`) strictly uses `ASCIItoLispM`. Both have been documented.

## 4. Conclusion
The specification for Milestone 3 (Autoboot Cold Load Command Execution & Stream Protocol) is fully mined and verified:
- Display output opcodes 0..5, 10, 11, 12 and keyboard input opcodes 128, 129 have exact bit layouts.
- Sun-UX character translation maps `\n` $\to$ `0215` (`SK_Return`), `\r` $\to$ `0212` (`SK_Line`), DEL $\to$ `0207` (`SK_Rubout`).
- Autoboot prompt detection is governed by `fep_status == RunningFEPStatus && !fep_busy && !fep_error`.
- Full specification report has been written to `.agents/explorer_ux_m3_1/spec_report.md`.

## 5. Verification Method
1. Inspect the mined specification report:
   - `view_file /home/pl/projects/ivory/.agents/explorer_ux_m3_1/spec_report.md`
2. Compare constants against ground truth Sun-UX source files:
   - `grep -n "clso" /home/pl/projects/ivory/genera-original/sun/sun-ux-support/src/symbolics_characters.h`
   - `grep -n "ASCIItoLispMTranslations" /home/pl/projects/ivory/genera-original/sun/sun-ux-support/src/symbolics_characters.h`
   - `grep -n "fep_busy" /home/pl/projects/ivory/genera-original/sun/sun-ux-support/src/autoboot.c`
3. Execute workspace regression tests:
   - `nix develop --command cargo test --workspace`
