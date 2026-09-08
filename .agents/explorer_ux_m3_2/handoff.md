# Milestone 3 Handoff Report: Cold Load Life Support Architecture

**Agent**: `teamwork_preview_explorer` (`.agents/explorer_ux_m3_2`)  
**Mission**: Milestone 3 Architecture Investigation for Display Queue Decoding, Keyboard Translation, and Flow Control Gating  
**Date**: 2026-09-08  
**Artifact Produced**: `/home/pl/projects/ivory/.agents/explorer_ux_m3_2/cold_load_architecture_report.md`

---

## 1. Observation

1. **Display Opcode Fallback Vulnerability**:
   In `crates/xl1200-emu/src/life_support/cold_load.rs` lines 206–216:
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
   In `crates/xl1200-emu/tests/m3_adversarial_tests.rs` lines 367–382:
   `cmd_ambiguous_draw = 0x0001_0041` (an opcode 0 `DrawChar` with font/modifier bit 1 and character 'A'). Because `high_op == 0` and `mid_op == 1`, the existing parser erroneously treats it as `SetCursorpos` (opcode 1), jumping cursor position rather than drawing 'A'.
   In `genera-original/sun/sun-ux-support/src/symbolics_characters.h` line 102:
   `#define clOpCode(op) ((op)>>24 & 0xff)` confirms canonical opcodes reside exclusively in `<31:24>`, while `<23:12>` are modifier/font bits (`clOpBits`).

2. **Character Translation Divergence**:
   In `crates/xl1200-emu/src/life_support/cold_load.rs` lines 271–282:
   ```rust
   pub fn ascii_to_lispm_char(ch: char) -> u32 {
       match ch {
           '\r' => 0o215,   // Return
           '\n' => 0o212,   // Line
           ...
           '\x7f' => 0o177, // Rubout (INCORRECT)
   ```
   In `genera-original/sun/sun-ux-support/src/symbolics_characters.h` lines 109–114:
   ```c
   #define ASCIItoLispMTranslations { 0010, 0210, \
                                      0011, 0211, \
                                      0012, 0215, \
                                      0014, 0214, \
                                      0015, 0212, \
                                      0177, 0207 }
   ```
   Unix newline `\n` (`0x0A` = 0012) must translate to `SK_Return` (`0215` / 141), which is the command execution activator in the FEP command loop. `\x7f` (`0177`) must translate to `SK_Rubout` (`0207` / 135), not `0o177`.

3. **Flow Control Missing in Keystroke Feeder**:
   In `crates/xl1200-emu/src/life_support/cold_load.rs` lines 185–194:
   `poll` drains `self.pending_keys` into `keyboard_queue` without verifying whether the FEP is running, idle, busy, or in an error state.
   In `genera-original/sun/sun-ux-support/src/autoboot.c` lines 82–85:
   ```c
   while (EmbCommAreaPtr->fep_status == RunningFEPStatus &&
          EmbQueueSpace(keyboard_input_queue) &&
          !EmbCommAreaPtr->fep_error &&
          !EmbCommAreaPtr->fep_busy) {
   ```
   In `crates/xl1200-emu/src/life_support/comm_area.rs` lines 429–431:
   `FepCommStatus::is_prompt_ready(&self)` checks `self.status == FEPStatus::Running && !self.busy && !self.error`, but is not yet wired to gate `ColdLoadChannel::send_char` or `ColdLoadChannel::poll`.

4. **Terminal Text Loss on Scrolling**:
   `TerminalState` in `crates/xl1200-emu/src/gui/terminal.rs` lines 73–79 drops rows above line 0 during `scroll_up()`. When long command outputs scroll past 24 lines, previous text is lost, making prompt matching and response verification difficult without an accumulator.

5. **Existing Diagnostic Test Baseline**:
   Running `nix develop --command cargo test --test ux1200_diagnostic_tests` passes 20/20 tests in 0.02s, and `cargo test --test e2e_fep_tests` passes 22/22 tests in 0.03s.

---

## 2. Logic Chain

1. **Step 1 (Opcode Parsing Reliability)**:
   From Observation 1, the legacy 16-bit shift fallback in `process_display_word` introduces an ambiguity between `DrawChar` with non-zero font bits (`<23:16>`) and legacy test opcodes. Because authentic firmware (`solstice-device.prom` and `IFEP-Kernel`) and Sun-UX life support (`symbolics_characters.h`) place opcodes in bits `<31:24>`, packet decoding must prioritize `<31:24>` and only consider `<23:16>` if the word matches specific legacy test signatures.

2. **Step 2 (FEP Command Invocation Compatibility)**:
   From Observation 2, Unix autoboot scripts and user inputs send `\n` to terminate lines. If `\n` maps to `SK_Line` (`0o212`) instead of `SK_Return` (`0o215`), the FEP command reader moves to the next line without evaluating the command. Reconciling `ascii_to_lispm_char` with `ASCIItoLispM` ensures `\n` triggers command evaluation and `\x7f` performs rubout.

3. **Step 3 (Race Condition Prevention via Flow Control)**:
   From Observation 3, when a command is entered, the FEP sets `fep_busy = 1` in `fepstat` while executing. If keystrokes continue to be injected while `fep_busy = 1`, characters are dropped or cause input corruption. Gating keystroke feeding on `is_prompt_ready` (`fep_status == Running && !fep_busy && !fep_error`) enforces serialized command execution per `autoboot.c`.

4. **Step 4 (Test Verification & Prompt Robustness)**:
   From Observation 4, adding an `OutputAccumulator` (stream transcript and completed line history) inside `ColdLoadChannel` preserves output across screen scrolling boundaries, allowing autoboot runners and integration tests to verify multi-line command output.

---

## 3. Caveats

- **Legacy 16-Bit Tests**: Some existing integration tests (e.g. `e2e_fep_tests.rs:86`) use `make_cold_load_command` with a 16-bit shift (`(op << 16) | arg`). The proposed decoder preserves backwards compatibility for legacy test words while eliminating the vulnerability for authentic 24-bit shifted words.
- **Pixel vs Character Dimensions**: When `character_width = 8` and `line_height = 16`, coordinates in `clsoSetCursorpos` represent pixels (0..640, 0..384). When `character_width = 1`, they represent character cells (0..80, 0..24). The adaptive coordinate converter handles both conventions seamlessly.
- **No Direct Source Changes**: Per the explorer archetype, no source files were modified. All designs are fully detailed in `cold_load_architecture_report.md`.

---

## 4. Conclusion

The Cold Load subsystem architecture in `xl1200-emu` is structurally sound but requires three specific enhancements for Milestone 3:
1. **Packet Decoding**: Replace naive mid-byte fallback with `DisplayPacket::decode`, fully handling opcodes 0, 1, 2, 3, 4, 5, 10, 11, 12 and adding `OutputAccumulator`.
2. **Character Translation**: Align `ascii_to_lispm_ux` and `lispm_to_ascii_ux` with `symbolics_characters.h` (`\n` $\rightarrow$ 0215, `\r` $\rightarrow$ 0212, `\x7f` $\rightarrow$ 0207).
3. **Flow Control Gating**: Wire `FepCommStatus::is_prompt_ready` into `send_char_gated` and `ColdLoadChannel::poll`, enforcing `fep_status == RunningFEPStatus && !fep_busy && !fep_error`.

---

## 5. Verification Method

1. **Unit & Diagnostic Suite Verification**:
   ```bash
   nix develop --command cargo test --test ux1200_diagnostic_tests
   nix develop --command cargo test --test e2e_fep_tests
   ```
   Must pass 100% with zero regressions.

2. **Inspect Architecture Report**:
   Review `/home/pl/projects/ivory/.agents/explorer_ux_m3_2/cold_load_architecture_report.md` for complete Rust structs, function signatures, and implementation blueprints.

3. **Invalidation Conditions**:
   - `DisplayPacket::decode` failing to decode `(ColdLoadOpcode::DrawChar.to_u32() << 24) | 0x41`.
   - `ascii_to_lispm_ux('\n')` returning anything other than `0o215`.
   - Injected characters being written to `keyboard_queue` when `fep_busy` is true or `fep_status != Running`.
