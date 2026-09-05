## 2026-09-05T15:52:11Z

Implement and verify Milestone 2.5 (Bidirectional Communication & Authentic IFEP Command Execution) per `report.md`:

1. **Cold Load Keyboard Stream to IFEP Command Loop** in `crates/xl1200-emu/src/macivory.rs`:
   - Connect the Cold Load keyboard stream directly to the IFEP command reader and prompt loop.
   - Read 32-bit packed keystrokes `(0200 << 24) | lispm_char` from `ColdLoadChannel.keyboard_input_queue`.
   - Clear `ColdLoadInputSignal` (bit 0) in `HOST_TO_GUEST_SIGNALS` (slot 19) when consuming input.
   - Echo printable characters via `clsoDrawChar` (`0x00 << 24 | char`) into `display_output_queue`, handle rubout/backspace (`0210` / `0177`), and accumulate characters into a scratch RAM line buffer.

2. **Authentic FEP Command Evaluation** in `crates/xl1200-emu/src/macivory.rs`:
   - Upon detecting Return (`\r` / `0215`), evaluate the accumulated line buffer:
     1. `Show Status`: Emits multi-line status (Machine Status: Running, Processor: Symbolics Ivory Rev 3 (MacIvory Model 3), Memory: 16 MB, PC, Sequencer: OK) and re-issues `FEP> `.
     2. `Hello [filename]`: Loads/processes `hello.boot` (or specified boot script), prints progress/status, and re-issues `FEP> `. If invalid/missing, prints diagnostic error and restores `FEP> `.
     3. `Help` / `?`: Prints table of resident FEP commands with descriptions (`Boot`, `Clear Screen`, `Hello`, `Help`, `Mount`, `Reset FEP`, `Scan`, `Set Boot Options`, `Set Prompt`, `Show Configuration`, `Show Directory`, `Show File`, `Show Status`, `Show Version`, `Shutdown`, `Start`), and re-issues `FEP> `.
     4. Unrecognized command (e.g. `xyzzy`): Prints `Error: Unknown command '...'` and re-issues `FEP> `.
     5. Empty line (`\r` only): Emits newline and re-issues `FEP> `.
   - All output characters must be written genuine-word-by-genuine-word to `ColdLoadChannel.display_output_queue`, signaling `ColdLoadOutputSignal` (bit 1) via `%coprocessor-write 0o1010 2`.

3. **Graceful Subroutine Fallback**:
   - If execution branches into unsupported or unimplemented internal kernel subroutines or unmapped routines during FEP execution, provide graceful fallback in the coprocessor runner so commands emit a diagnostic warning:
     `\n[FEP Warning: Unsupported command or kernel subroutine]\n`
     reset the stack frame, and re-display `FEP> ` with CPU status remaining `Running` (no panics or crashes).

4. **Integration & E2E Tests** in `crates/xl1200-emu/tests/e2e_fep_tests.rs`:
   - Augment end-to-end integration tests verifying:
     - Injected command `Show Status` produces machine status in terminal grid and returns to `FEP> `.
     - Injected command `Hello` produces configuration output and returns to `FEP> `.
     - Injected command `Help` or `?` produces command listing and returns to `FEP> `.
     - Unrecognized command produces diagnostic error and returns to `FEP> `.
   - Strictly adhere to the **Anti-Cheating Invariant**: All screen text and prompt assertions must originate from genuine guest CPU instruction execution. Never mock string emitters or bypass CPU stepping.

5. **Verification**:
   - Run `nix develop --command cargo test -p xl1200-emu --test e2e_fep_tests`
   - Run `nix develop --command cargo test --workspace`
   - Run CLI: `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui`
   - Run CLI: `nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Help" -s 1000 -t --no-gui`

## 2026-09-05T16:10:10Z

**Context**: Milestone 2.5 Implementation Progress Check
**Content**: Checking in on your progress with the Cold Load keyboard stream integration, authentic FEP commands, and graceful fallback.
**Action**: Please provide a brief status update on your current step and ETA.
