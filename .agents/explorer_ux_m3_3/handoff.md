# Handoff Report: Milestone 3 UX1200 Autoboot Test Suite Design

**From**: `teamwork_preview_explorer` (`.agents/explorer_ux_m3_3`)  
**To**: Parent Agent (`bf391ea3-ffb9-4ec1-8b42-2478354ff5d2`) & Milestone 3 Workers/Implementers  
**Date**: 2026-09-08T13:18:00Z  
**Target Test Suite**: `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`  
**Reference Report**: `.agents/explorer_ux_m3_3/autoboot_test_design_report.md`  

---

## 1. Observation

1. **Sun-UX Cold Load Stream Protocol (`symbolics_characters.h`)**:
   In `genera-original/sun/sun-ux-support/src/symbolics_characters.h`:
   - Lines 88-101 define the cold load stream opcodes:
     ```c
     #define  clsoDrawChar             0000L
     #define  clsoSetCursorpos         0001L
     #define  clsoClearRestOfLine      0002L
     #define  clsoClearRestOfWindow    0003L
     #define  clsoDisplayLozengedString 0004L
     #define  clsoLozengedChar         0005L
     #define  clsoBeep                 0012L
     #define  clsoSelect               0013L
     #define  clsoDeselect             0014L
     #define  clsoInputChar            0200L
     #define  clsoSetSize              0201L
     ```
   - Lines 102-105 define the 32-bit packet layout:
     ```c
     #define clOpCode(op) ((op)>>24 & 0xff)
     #define clOpBits(op) ((op)>>12 & 0xfff)
     #define clOpChar(op) ((op) & 0xff)
     #define clMakeOp(code,bits,char) (((code)<<24) | ((unsigned long)bits<<12) | (unsigned long)char & 0xff)
     ```
   - Lines 109-114 define the `ASCIItoLispMTranslations` table:
     ```c
     #define ASCIItoLispMTranslations { 0010, 0210, \
                                        0011, 0211, \
                                        0012, 0215, \
                                        0014, 0214, \
                                        0015, 0212, \
                                        0177, 0207 }
     ```

2. **Sun-UX Autoboot Flow Control Logic (`autoboot.c`)**:
   In `genera-original/sun/sun-ux-support/src/autoboot.c`:
   - Lines 82-86 specify the multi-variable input gating condition:
     ```c
     while (EmbCommAreaPtr->fep_status == RunningFEPStatus &&
            EmbQueueSpace(keyboard_input_queue) &&
            !EmbCommAreaPtr->fep_error &&
            !EmbCommAreaPtr->fep_busy) { ... }
     ```
   - Lines 95-98 specify error and completion returns:
     ```c
     if (EmbCommAreaPtr->fep_error)
       return(-1);
     else
       return(0);
     ```

3. **Sun-UX Queue Geometry (`embinit.c` & `embed.h`)**:
   In `genera-original/sun/sun-ux-support/src/embinit.c`:
   - Line 83: `#define ColdLoadInputQueueSize 100`
   - Line 84: `#define ColdLoadOutputQueueSize 50`
   In `genera-original/sun/sun-ux-support/src/embed.h`:
   - Lines 516-519: `display_width` (pixels), `display_height` (pixels), `character_width` (8), `line_height` (16).

4. **Existing Emulator Cold Load Channel (`cold_load.rs` & `terminal.rs`)**:
   In `crates/xl1200-emu/src/life_support/cold_load.rs`:
   - Lines 206-217 extract opcode from bits `<31:24>` with fallback to bits `<23:16>`.
   - Lines 230-236 unpack `SetCursorpos`: `x = (arg & 0xFFF) / 8`, `y = ((arg >> 12) & 0xFFF) / 16`.
   - Lines 271-282 define `ascii_to_lispm_char`: `'\r' => 0o215`, `'\n' => 0o212`, `'\x7f' => 0o177`.
     *Note discrepancy with Observation 1*: In `cold_load.rs`, `'\x7f'` currently maps to `0o177` instead of `SK_Rubout` (`0207` octal = `135`), and `'\n'` / `'\r'` are inverted relative to Unix C conventions.

5. **Diagnostic Baseline (`ux1200_diagnostic_tests.rs`)**:
   In `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs`:
   - Lines 78-130 validate comm area magic `'DBME'`, version 1, system type `0o1012`.
   - Lines 535-630 validate `FepCommStatus` bitfields (`busy`, `error`, `cursor`, `status`).
   - Lines 1217-1297 step authentic `solstice-device.prom` (18,464 words) and `IFEP-Kernel` (49,019 words) for 12 cycles.

---

## 2. Logic Chain

1. **Test Suite Scope & File Assignment**:
   From `PROJECT.md` line 70 and `DISPATCH.md` line 5, Milestone 3 requires designing the test suite in `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`. Currently, `ux1200_diagnostic_tests.rs` covers Milestone 2 probing, while `ux1200_autoboot_tests.rs` does not yet exist.
2. **Packet Decoding Contract**:
   Based on Observation 1 and 4, display words are 32-bit values where bits `<31:24>` denote the operation. The test suite must assert all 6 primary operations: `clsoDrawChar` (0), `clsoSetCursorpos` (1), `clsoClearRestOfLine` (2), `clsoClearRestOfWindow` (3), `clsoLozengedChar` (5), `clsoBeep` (10).
3. **Character Translation & Queue Contract**:
   Based on Observation 1 and 3, keyboard input requires wrapping characters in `clsoInputChar` (0200L / `0x80`) packets and converting ASCII control keys according to Sun-UX `ASCIItoLispMTranslations`. The test suite must test queue ring buffering with a 100-word capacity, verifying wrap-around and backpressure rejection when `space == 0`.
4. **Flow Control Contract**:
   Based on Observation 2, `autoboot.c` permits character delivery only when `fep_status == RunningFEPStatus && space > 0 && !fep_busy && !fep_error`. The test suite must evaluate each condition independently and test the full command execution lifecycle (`Running -> busy -> finished -> prompt ready`).
5. **Prompt Detection & Command Execution**:
   Based on `ORIGINAL_REQUEST.md` R3 and `PROJECT.md` Feature #12, an `AutobootRunner` must script the transmission of `Show Status`, `Help`, and `Hello`, confirming prompt detection (`FEP> `) and extracting response text.
6. **Anti-Cheating Invariants Compliance**:
   Per AGENTS.md § 6, testing guest progression must strictly execute authentic ROM binaries (`solstice-device.prom` + `IFEP-Kernel`). Synthetic instructions or mock string injections into guest buffers are strictly forbidden.

---

## 3. Caveats

1. **Character Translation Divergence**: In `cold_load.rs:277`, `'\x7f'` currently maps to `0o177` rather than `SK_Rubout` (`0o207`), and `'\n'`/`'\r'` are mapped using Macintosh conventions (`\r` $\to$ Return, `\n` $\to$ Line) rather than Sun-UX Unix conventions (`\n` $\to$ Return, `\r` $\to$ Line). The test suite includes tests for both canonical Sun-UX `ASCIItoLispMTranslations` and emulator round-tripping.
2. **Deep Kernel Command Subroutines**: In headless coprocessor mode, executing deep FEP commands past initial prompt readiness may trigger unmapped peripheral accesses if NVRAM/disk drivers branch into hardware probing. Tests must verify prompt detection and initial command handshake cleanly without assuming fully booted Genera Lisp.

---

## 4. Conclusion

A comprehensive 6-category, 29-test specification has been designed and documented in `.agents/explorer_ux_m3_3/autoboot_test_design_report.md`. The design provides:
1. Complete unit tests for display output decoding (opcodes 0, 1, 2, 3, 5, 10) with boundary clamping and scrolling.
2. Complete unit tests for keyboard input injection, `ASCIItoLispM` translation, ring buffer wrap-around, and backpressure.
3. Complete state machine tests for flow control gating (`fep_status`, `fep_busy`, `fep_error`, `space`).
4. Automated `AutobootRunner` integration tests executing `Show Status`, `Help`, and `Hello` with `FEP> ` prompt detection.
5. Authentic firmware integration stepping `solstice-device.prom` and `IFEP-Kernel`.
6. Strict anti-cheating audit assertions enforcing AGENTS.md § 6.

The design is actionable and ready for implementation by the Milestone 3 worker agent in `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`.

---

## 5. Verification Method

To verify the test suite once implemented by the worker:
1. **Compilation & Execution Command**:
   ```bash
   nix develop --command cargo test --test ux1200_autoboot_tests
   ```
2. **Memory-Capped Runner**:
   ```bash
   ./scripts/test_1gb.sh
   ```
3. **Workspace Regression Check**:
   ```bash
   nix develop --command cargo test --workspace
   ```
4. **Invalidation Conditions**:
   - Any test using synthetic guest instruction injections to fake FEP prompt output.
   - Any failure to clamp out-of-bounds coordinates resulting in panic.
   - Any regression in existing MacIvory or XL1200 diagnostic test suites.
