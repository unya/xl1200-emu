# Dispatch: Worker Milestone 3 — Cold Load Console Drawing & Keyboard Queue Interaction

## Assigned Files (Exclusive Write Ownership)
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/life_support/terminal.rs`
- `crates/xl1200-emu/src/main.rs`
- `crates/xl1200-emu/src/macivory.rs`

## References
- User requirements: `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md`
- Master project plan: `/home/pl/projects/ivory/PROJECT.md`
- Survey Explorer 3 report: `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_3/handoff.md`
- Reference C sources: `docs/reference/macivory/substrate/kernel/Cold-Load.c`, `embed.h`
- OpenGenera sources: `og2/combined-release/sys.sct/sys/cold-load-stream.lisp`

## Milestone 3 Requirements
1. **Opcode Extraction & Argument Decoding (`cold_load.rs`)**:
   - In `ColdLoadChannel::process_display_word`: command words from guest contain opcode in bits `<31:24>` (`(word >> 24) & 0xFF`) and argument in bits `<23:0>` (`word & 0x00FF_FFFF`).
   - Ground truth opcodes:
     - `0`: `DrawChar` — character code in `arg` (bits 15:0 or 7:0).
     - `1`: `SetCursorpos` — unpack 12-bit X and 12-bit Y: `raw_x = arg & 0xFFF`, `raw_y = (arg >> 12) & 0xFFF`. Translate pixel coordinates to grid cells: `x = raw_x / 8`, `y = raw_y / 16`.
     - `2`: `ClearRestOfLine` — clear from current cursor X to end of line.
     - `3`: `ClearRestOfWindow` — clear from current cursor to bottom of window.
     - `10`: `Beep` — audio bell / no-op.
2. **Channel Geometry & Queue Offsets (`cold_load.rs`, `macivory.rs`)**:
   - Align channel type to `6` (`EMB_COLD_LOAD_CHANNEL_TYPE`).
   - Fix pixel dimensions to 640 width, 384 height, font 8x16 (80 columns, 24 lines).
   - Relocate queue addresses: `kbd_queue_addr` at `base + 80` and `dsp_queue_addr` at `base + 200` to avoid colliding with `progress_note` (words 9..=76).
   - Harmonize `macivory.rs` cold load offsets and channel type 6 with `ColdLoadChannel`.
3. **LispM Character Translation (`terminal.rs` or `cold_load.rs`)**:
   - Handle Symbolics Return character `0o215` (141) as newline / carriage return, advancing the grid cursor.
   - Handle backspace (`0o10` or `0o177`), carriage return (`\r`), newline (`\n`).
4. **Prompt Detection & Command Injection (`terminal.rs`, `main.rs`)**:
   - Implement `has_prompt(&self, prompt: &str) -> bool` on `TerminalState` / `ColdLoadChannel` to detect `"FEP> "` anywhere in the terminal buffer.
   - Implement `screen_text(&self) -> String` to dump the 80x24 buffer.
   - In `main.rs`: when `--send-command <CMD>` is specified, wait or step until `has_prompt("FEP> ")` is true, inject the ASCII keystrokes followed by Return (`0o215` or `\r`) into `keyboard_input_queue`, and step until the command is consumed by the guest.
5. **Testing & Verification**:
   - Ensure all existing tests continue to pass: `nix develop --command cargo test --workspace`.
   - Add unit tests in `cold_load.rs` and `terminal.rs` for opcode extraction, 12-bit coordinate unpacking, `0o215` newline handling, and `has_prompt`.
   - Verify `--send-command` CLI behavior.
6. **Handoff**:
   - Document all changes and verification outputs in `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md`.

## 2026-09-05T02:58:36Z
You are Worker Milestone 3: Cold Load Console & Keyboard Queue Interaction. Your working directory is `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/`.
You exclusively own:
- `crates/xl1200-emu/src/life_support/cold_load.rs`
- `crates/xl1200-emu/src/life_support/terminal.rs`
- `crates/xl1200-emu/src/main.rs`
- `crates/xl1200-emu/src/macivory.rs`

MANDATORY INTEGRITY WARNING:
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

CRITICAL INSTRUCTIONS:
1. First read the original user request at `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` and repository guidelines at `/home/pl/projects/ivory/AGENTS.md`.
2. Read your task assignment at `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/DISPATCH.md` and the master plan at `/home/pl/projects/ivory/PROJECT.md`.
3. Consult reference sources:
   - `docs/reference/macivory/substrate/kernel/Cold-Load.c`
   - `docs/reference/macivory/substrate/include/embed.h`
   - `og2/combined-release/sys.sct/sys/cold-load-stream.lisp`
   - Survey Explorer 3 report at `/home/pl/projects/ivory/.agents/teamwork_preview_explorer_survey_3/handoff.md`
4. Implement Milestone 3 requirements:
   - In `cold_load.rs`: fix opcode extraction (`(word >> 24) & 0xFF`), coordinate unpacking (`raw_x = arg & 0xFFF`, `raw_y = (arg >> 12) & 0xFFF`, `x = raw_x / 8`, `y = raw_y / 16`).
   - Fix window geometry to 640x384 (8x16 font, 80x24 cells), channel type 6 (`EMB_COLD_LOAD_CHANNEL_TYPE`), relocate queues to `base + 80` (kbd) and `base + 200` (dsp).
   - In `terminal.rs` / `cold_load.rs`: handle Symbolics Return `0o215` as newline/carriage return, implement `has_prompt(&self, prompt: &str) -> bool`, and `screen_text(&self) -> String`.
   - In `main.rs`: synchronize `--send-command` with prompt readiness (`has_prompt("FEP> ")`), inject command keystrokes + Return into keyboard queue, and step until consumed.
   - Reconcile `macivory.rs` cold-load definitions to type 6 and match queue offsets.
5. Run tests:
   `nix develop --command cargo test --workspace`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui`
   `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
6. Write your handoff report to `/home/pl/projects/ivory/.agents/teamwork_preview_worker_m3_1/handoff.md` and send a message when complete.
