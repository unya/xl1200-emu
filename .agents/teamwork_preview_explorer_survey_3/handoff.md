# Handoff Report: Survey Explorer 3 — Cold Load Console Drawing & Keyboard Queue Interaction (R3)

## 1. Observation
1. **Opcode Decoding Shift Bug**:
   In `/home/pl/projects/ivory/crates/xl1200-emu/src/life_support/cold_load.rs` lines 175–179:
   ```rust
   while let Some(word_val) = self.display_queue.take_word(bus) {
       let opcode_val = (word_val >> 16) & 0xFFFF;
       let arg = word_val & 0xFFFF;
       let opcode = ColdLoadOpcode::from(opcode_val);
   ```
   Contrast with `/home/pl/projects/ivory/docs/reference/macivory/substrate/Cold-Load.c` lines 717–718:
   ```c
   op_code = (Command >> 24) & 0xFFL;
   data = Command & 0xFFFFFFL;
   ```
   And `/home/pl/projects/ivory/og2/combined-release/sys.sct/sys/cold-load-stream.lisp.~6~` lines 60–62:
   ```lisp
   ;;; Characters sent over the line are 32 bits, the top 8 bits are the opcode
   ;;; and the low 24 bits the argument(s).
   ```
   Because `cold_load.rs` shifts by 16 rather than 24, all opcodes with values > 0 (`SetCursorpos` = 1, `ClearRestOfLine` = 2, `ClearRestOfWindow` = 3, `Beep` = 10, etc.) evaluate to `0x0100`, `0x0200`, `0x0300`, `0x0A00` which are decoded as `ColdLoadOpcode::Unknown` and ignored.

2. **`SetCursorpos` Coordinate Unpacking Bug**:
   In `/home/pl/projects/ivory/crates/xl1200-emu/src/life_support/cold_load.rs` lines 190–194:
   ```rust
   ColdLoadOpcode::SetCursorpos => {
       let x = ((arg >> 8) & 0xFF) as usize;
       let y = (arg & 0xFF) as usize;
       self.terminal.set_cursor(x, y);
   }
   ```
   Contrast with `/home/pl/projects/ivory/docs/reference/macivory/substrate/Cold-Load.c` lines 732–733:
   ```c
   x = (data & 0x000FFFL) + 3;
   y = ((data & 0xFFF000L) >> 12) + ColdLoadChannelPtr->base_line_offset;
   ```
   And `/home/pl/projects/ivory/linux-vlm/life-support/cold_load.c` lines 1328–1329:
   ```c
   current_x = command & 0xfff;
   current_y = (command>>12) & 0xfff;
   ```

3. **Missing LispM-to-ASCII Output Conversion**:
   In `/home/pl/projects/ivory/crates/xl1200-emu/src/life_support/cold_load.rs` lines 181–183:
   ```rust
   ColdLoadOpcode::DrawChar => {
       let ch = (arg & 0xFF) as u8 as char;
       self.terminal.draw_char(ch);
   ```
   From `/home/pl/projects/ivory/docs/reference/macivory/substrate/ASCII-LispM-Code-Conversions.c` lines 77–109:
   Symbolics Return is `0o215` (141). When `(arg & 0xFF) as u8 as char` is passed to `TerminalState::draw_char`, it evaluates to Latin-1 control character `'\u{8d}'`. It does not match `'\r'` or `'\n'`, so `cursor_x` is not reset and `cursor_y` is not incremented.

4. **Channel Header & Queue Collision**:
   In `/home/pl/projects/ivory/crates/xl1200-emu/src/life_support/cold_load.rs` lines 102–106:
   ```rust
   let kbd_queue_addr = base_addr + 32;
   let dsp_queue_addr = base_addr + 96;
   ```
   In `/home/pl/projects/ivory/docs/reference/macivory/substrate/embed.h` lines 569–586:
   `progress_note` occupies words `9..=76` (77 words). Placing `kbd_queue_addr` at `base_addr + 32` overlaps the queue directly over `progress_note.string`.

5. **Current Test Run**:
   `nix develop --command cargo test` executes 32 tests in `xl1200_emu` and passes.
   `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui` runs, queues `"Show Status"` at cycle 0, and steps instructions.

## 2. Logic Chain
1. From Observation 1: The ground truth in `Cold-Load.c` and Genera `cold-load-stream.lisp` defines the opcode in bits `<31:24>` and data in bits `<23:0>`. Because `cold_load.rs` shifts by 16 bits, non-zero opcodes produce values `>= 256` and are never handled by the opcode dispatch.
2. From Observation 2: Unpacking `x` from bits `<15:8>` and `y` from bits `<7:0>` completely inverts and corrupts the coordinates compared to the reference implementation (`x` in bits `<11:0>`, `y` in bits `<23:12>`).
3. From Observation 3: The Lisp machine outputs newline/carriage return as LispM character code `0o215`. Without a translation function (`lispm_to_ascii_char`), the terminal grid never executes line breaks on FEP text output.
4. From Observation 4: The 77-word header size of `EmbColdLoadChannel` requires queues to begin at or after word 80 to prevent data corruption between `progress_note` and the circular queue buffer.
5. From Observation 5: Keystrokes queued at cycle 0 are vulnerable to being wiped if the guest boot sequence resets the queue before entering the FEP command loop. Command delivery should be synchronized with prompt appearance (`FEP> `).

## 3. Caveats
- No CPU instruction pipeline or memory translation changes were investigated; those are within the scope of Survey Explorers 1 and 2.
- The precise delay in CPU cycles before the FEP command loop reaches the prompt depends on CPU instruction emulation speed and function call completion.

## 4. Conclusion
Requirement R3 has a clear, well-scoped path to completion:
1. Fix opcode extraction in `cold_load.rs`: `let opcode_val = (word_val >> 24) & 0xFF;` and `let arg = word_val & 0x00FF_FFFF;`.
2. Fix `SetCursorpos` parameter extraction: `raw_x = arg & 0xFFF; raw_y = (arg >> 12) & 0xFFF;`.
3. Add `lispm_to_ascii_char(code: u32) -> char` and apply it to character drawing.
4. Move `kbd_queue_addr` to `base_addr + 80` and `dsp_queue_addr` to `base_addr + 200`.
5. Implement `screen_text()`, `line_text(row)`, and `has_prompt(prompt)` on `TerminalState`.
6. Synchronize `--send-command` with `has_prompt("FEP> ")`.
7. Add dedicated unit and integration tests for opcode decoding, queue lifecycle, and command consumption.

## 5. Verification Method
1. **Automated Unit Tests**:
   Run `nix develop --command cargo test`
2. **Opcode Dispatch Verification**:
   Inspect `crates/xl1200-emu/src/life_support/cold_load.rs` to verify that `(word_val >> 24) & 0xFF` is used.
3. **CLI End-to-End Stepping**:
   Run `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
   Ensure command is queued and output renders without crashing or corruption.
