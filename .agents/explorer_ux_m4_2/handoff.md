# Handoff Report — explorer_ux_m4_2 (M4 CLI & Streaming Architect)

## 1. Observation
- **Observation 1 (Missing Stdin Ingestion in `main.rs`)**:
  In `crates/xl1200-emu/src/main.rs:367-461`, the execution loop for `--no-gui` only checks `dbg.is_interrupted()`, `max_cycles_limit`, `--send-command`, and calls `dbg.step_instruction()`. Keystrokes from `stdin` are never polled or read when `gui_window` is `None`.
- **Observation 2 (Heartbeat Console Mangling)**:
  In `crates/xl1200-emu/src/main.rs:451-460`:
  ```rust
  if dbg.cpu.state.cycle_count >= last_heartbeat_cycle + 10_000 {
      last_heartbeat_cycle = (dbg.cpu.state.cycle_count / 10_000) * 10_000;
      println!(
          "[*] Cycle progress: {:>6}/{} cycles | PC={:?} | SP={:?}",
          ...
      );
  }
  ```
  This stdout heartbeat interrupts and mangles guest FEP prompt/text emitted by `ColdLoadChannel::process_display_word`.
- **Observation 3 (Character Translation Table Discrepancy)**:
  In `crates/xl1200-emu/src/life_support/cold_load.rs:380-383`:
  `ColdLoadChannel::send_char` calls `ascii_to_lispm_char(ch)` (MacIvory table) instead of `ascii_to_lispm_ux(ch)` (Sun-UX table at `cold_load.rs:222-234`). In `ascii_to_lispm_ux`: `\n` maps to `SK_RETURN` (`0o215` = 141) which executes commands, and `\x7f` maps to `SK_RUBOUT` (`0o207` = 135).
- **Observation 4 (Flow Control Gating in `cold_load.rs`)**:
  In `crates/xl1200-emu/src/life_support/cold_load.rs:440-464`:
  `send_char_gated` evaluates `status.status == Halted`, `status.error`, `status.busy`, and `self.keyboard_queue.space(bus) == 0`. In `AutobootRunner::step_input` (`cold_load.rs:661-693`), keystrokes are injected only when `!fep_busy && !fep_error && space > 0`.
- **Observation 5 (Authentic Solstice Reset Execution)**:
  Running `nix develop --command cargo run --bin xl1200-emu -- --ux1200 -s 25 -t 1 --no-gui` traces cycles 1 to 20 from reset vector `0o777400100` (`0x00f88e40`) through Solstice table entry in `IFEP-Kernel` (`0o777553140`), executing instructions until halting at cycle 19 on table trailer word `DataType::Null`.
- **Observation 6 (Workspace Health)**:
  `nix develop --command cargo test` executes 29 unit/integration tests in `ux1200_autoboot_tests.rs`, 20 tests in `ux1200_diagnostic_tests.rs`, and all suite tests across the workspace, passing 100% in 5.8s.

---

## 2. Logic Chain
1. From Observation 1, because `main.rs` never reads from `std::io::stdin()` when running with `--ux1200 --no-gui`, user keystrokes cannot reach the guest FEP in live interactive sessions.
2. Direct blocking calls to `stdin().read()` on the CPU stepping thread would freeze emulator execution when the user is idle. Therefore, non-blocking ingestion requires a dedicated reader thread transmitting `StdinEvent` over an `mpsc::channel`, polled every N steps.
3. From Observation 3 and Observation 4, keystrokes received from `stdin` must be converted via `ascii_to_lispm_ux` (with raw Enter `\r` normalized to `\n` -> `SK_RETURN`) and injected using `send_char_gated`. If the FEP is busy, keys must buffer in `cold_load.pending_keys` without dropping.
4. From Observation 2, to prevent display corruption, heartbeat messages must be suppressed from `stdout` during streaming mode, and raw-mode newlines must expand `\n` to `\r\n`.
5. From Observation 5 and Observation 6, the emulator already correctly hosts authentic Solstice firmware and passes all diagnostic and autoboot tests. Connecting this infrastructure to host `stdin`/`stdout` satisfies Requirement R4 of `ORIGINAL_REQUEST.md` and Milestone 4 of `PROJECT.md`.

---

## 3. Caveats
- Host operating system dependency: Terminal raw mode configuration (`RawTerminalGuard`) utilizes POSIX `termios` via `libc`. On non-POSIX hosts (e.g. Windows without WSL), fallback to non-canonical standard I/O or a stub guard is necessary.
- Ctrl-C vs FEP Abort: In raw mode, byte `0x03` (Ctrl-C) can either trigger an emulator interrupt/exit or be forwarded as Symbolics `SK_ABORT` (`0o221`). The recommended design maps `Ctrl-]` (`0x1D`) to emulator exit, allowing `Ctrl-C` to abort guest commands cleanly, or traps SIGINT via `ctrlc`.

---

## 4. Conclusion
The live interactive terminal streaming architecture is fully specified in `/home/pl/projects/ivory/.agents/explorer_ux_m4_2/cli_streaming_architecture_report.md`. It provides:
1. `RawTerminalGuard` using RAII `libc::termios` for safe TTY raw mode.
2. `NonBlockingStdinReader` on a background thread with an `mpsc::channel`.
3. Gated injection into `ColdLoadChannel` via `send_char_gated` and `ascii_to_lispm_ux`.
4. Output stream decoding with `\r\n` expansion, ANSI line/window clears, and stdout flushing.
5. Dual-mode support for both interactive TTYs and headless CI pipelines.

---

## 5. Verification Method
1. **Workspace Compilation & Tests**:
   ```bash
   nix develop --command cargo build --workspace
   nix develop --command cargo test
   ```
   Must pass with 0 failures and 0 regressions.
2. **Interactive TTY Inspection**:
   Run `nix develop --command cargo run --bin xl1200-emu -- --ux1200 --no-gui` in an authentic terminal. Verify:
   - Keystrokes appear cleanly without double echoing.
   - Rubout / Backspace deletes characters.
   - Enter executes commands.
   - No `[*] Cycle progress` heartbeats slice through prompt lines.
   - Ctrl-] or Ctrl-C cleanly exits and restores terminal settings.
3. **Automated Headless Pipe Verification**:
   ```bash
   echo "Show Status" | nix develop --command cargo run --bin xl1200-emu -- --ux1200 --no-gui --send-command "Show Status" -s 1000 -t
   ```
   Verifies non-TTY batch execution and clean exit code 0.
