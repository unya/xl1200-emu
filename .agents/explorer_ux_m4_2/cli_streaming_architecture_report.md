# Live Interactive Terminal Streaming Architecture Report
**Author**: `explorer_ux_m4_2` (M4 CLI & Streaming Architect)  
**Date**: 2026-09-08  
**Scope**: Symbolics UX1200 Coprocessor (`--ux1200 --no-gui`) Live Interactive Streaming, Non-Blocking Stdin, Gated Queue Injection, Stdout Flushing, and Prompt Synchronization (Milestone 4 / Feature 13).

---

## 1. Executive Summary

Milestone 4 of the Symbolics Ivory project establishes live bidirectional interaction with the Front End Processor (FEP) in headless coprocessor mode (`--ux1200 --no-gui`). Previous milestones successfully achieved:
1. **Milestone 1**: Authentic Solstice firmware loading (`solstice-device.prom`, 18,464 words) and dynamic kernel RAM mapping (`IFEP-Kernel`, 49,019 words).
2. **Milestone 2**: FEP status and diagnostic probing harness modeled on SunOS `test.c` (`test-ivory`), verifying communication area integrity and state transitions.
3. **Milestone 3**: Cold load queue packet decoding and scripted autoboot execution modeled on SunOS `autoboot.c` and `cold_x.c`.

This report delivers the complete architectural design for **Feature 13: Interactive Terminal Streaming Mode**. It addresses the final gap between scripted unit testing and live human/automated interaction: connecting the host operating system's standard input and standard output to the guest `ColdLoadChannel` queues (`keyboard_input_queue` and `display_output_queue`).

### Core Architectural Innovations Designed
1. **RAII Raw Mode Management (`RawTerminalGuard`)**: Uses standard POSIX `termios` via `libc` to dynamically switch host TTY into non-canonical, un-echoed mode, guaranteeing restoration upon normal exit, signal interruption, or error panic.
2. **Non-Blocking Background Stdin Pump (`NonBlockingStdinReader`)**: Offloads host input reading to an asynchronous worker thread using an unbounded `mpsc::channel`, preventing any CPU emulation thread stalls while maintaining sub-millisecond keystroke responsiveness.
3. **Flow-Control-Gated Packet Injection**: Strictly enforces Sun-UX flow control rules (`fep_status == Running && !fep_busy && !fep_error && space > 0`) using `ascii_to_lispm_ux` character translation, buffering bursts during command execution without dropping keys.
4. **ANSI/VT100 Display Stream Demultiplexer**: Streams decoded characters from `display_queue` directly to host `stdout`, managing raw-mode `\r\n` newline expansion, ANSI line clearing (`\x1b[K`), window clearing (`\x1b[J`), and lozenged formatting.
5. **Dual-Personality Execution Engine**: Automatically detects whether standard input is an interactive TTY (`is_terminal()`) or an automated pipeline (file/pipe/CI), switching transparently between live streaming and automated batch execution.

---

## 2. Current State Analysis (`main.rs`, `terminal.rs`, `cold_load.rs`)

An exhaustive review of `crates/xl1200-emu/src/main.rs`, `crates/xl1200-emu/src/life_support/cold_load.rs`, and the terminal implementations (`crates/xl1200-emu/src/gui/terminal.rs`, `crates/xl1200-emu/src/life_support/terminal.rs`) revealed several key architectural findings:

### 2.1 Control Flow in `main.rs`
In `main.rs` lines 332–461:
- Continuous execution runs in a tight loop stepping instructions:
  ```rust
  loop {
      if dbg.is_interrupted() { ... }
      if let Some(limit) = max_cycles_limit { ... }
      if !continuous && step_count >= max_steps { ... }
      #[cfg(feature = "gui")]
      if let Some(ref mut win) = gui_window {
          // Polls SDL3 window events every 1024 steps
      }
      // Checks prompt for --send-command
      match dbg.step_instruction() { ... }
      if dbg.cpu.state.halted { ... }
      step_count += 1;
      if dbg.cpu.state.cycle_count >= last_heartbeat_cycle + 10_000 { ... }
  }
  ```
- **Defect 1 (Missing Stdin Ingestion)**: When running headless with `--no-gui` (where `gui_window` is `None`), the execution loop never polls or reads standard input. Keystrokes typed by a user in the terminal are ignored; the user is locked out of the running FEP console.
- **Defect 2 (Heartbeat Stream Mangling)**: Every 10,000 cycles, `main.rs` prints:
  `println!("[*] Cycle progress: {:>6}/{} cycles | PC={:?} | SP={:?}");`
  Because guest output characters are printed directly to `stdout` via `ColdLoadChannel::process_display_word`, these emulator progress messages slice directly through the FEP prompt and output lines, producing garbled terminal displays.
- **Defect 3 (Ambiguous `--interactive` Flag)**: Passing `--interactive` currently drops into `dbg.run_interactive()`, which is the emulator's internal debugger REPL (inspecting Ivory registers and memory), NOT the FEP command console.

### 2.2 Character Encoding Inconsistency in `cold_load.rs`
- In `cold_load.rs` line 380:
  `ColdLoadChannel::send_char` calls `ascii_to_lispm_char(ch)` (the MacIvory table).
- In `cold_load.rs` line 222:
  `ascii_to_lispm_ux(ch)` (the authentic Sun-UX Solstice table from `symbolics_characters.h`) correctly maps:
  - `\n` -> `SK_RETURN` (0o215 = 141 decimal): Commits and executes FEP commands.
  - `\r` -> `SK_LINE` (0o212 = 138 decimal): Moves cursor down.
  - `\x7f` -> `SK_RUBOUT` (0o207 = 135 decimal): Erases previous character.
  - `\x08` -> `SK_BACKSPACE` (0o210 = 136 decimal).
- Calling `send_char` rather than `send_char_gated` bypasses the Sun-UX Solstice translation and ignores the FEP busy flag.

### 2.3 Terminal Module Organization
Currently, terminal state is located in `crates/xl1200-emu/src/gui/terminal.rs` (re-exported by `crates/xl1200-emu/src/life_support/terminal.rs`). There is no root-level `crates/xl1200-emu/src/terminal.rs`. Implementing a dedicated `crates/xl1200-emu/src/terminal.rs` as the primary live streaming module creates a clean, cohesive boundary.

---

## 3. Detailed Architecture Design

### 3.1 Data Flow Pipeline
```
+-----------------------------------------------------------------------------------+
| Host Terminal (TTY) / Pipeline                                                    |
+-----------------------------------------------------------------------------------+
         | (Keystrokes / Bytes)                                ^ (ANSI Text / Stream)
         v                                                     |
+------------------------------------+             +--------------------------------+
| NonBlockingStdinReader             |             | Output Demux / Stdout Streamer |
| - Background worker thread         |             | - \r\n newline expansion       |
| - std::sync::mpsc::channel         |             | - \x1b[K clear line            |
| - EOF / Ctrl-C / Ctrl-] detection  |             | - \x1b[J clear window          |
+------------------------------------+             | - Lozenged brackets [FEP]      |
         | StdinEvent::Byte                            +--------------------------------+
         v                                                             ^
+------------------------------------+                                 |
| Flow-Control Input Buffer          |                                 |
| - pending_keys: VecDeque<char>     |                                 |
| - gated on:                        |                                 |
|   fep_status == Running &&         |                                 |
|   !fep_busy && !fep_error &&       |                                 |
|   space > 0                        |                                 |
+------------------------------------+                                 |
         | send_char_gated(ascii_to_lispm_ux)                          |
         v                                                             |
+-----------------------------------------------------------------------------------+
| SystemBus Physical Memory (Zone 31 / 0o001012000)                                 |
|   +-------------------------------+             +-------------------------------+ |
|   | keyboard_input_queue          |             | display_output_queue          | |
|   | (base+80, 32 words)           |             | (base+200, 128 words)         | |
|   +-------------------------------+             +-------------------------------+ |
|                   |                                             ^                 |
|                   v                                             |                 |
|   +-----------------------------------------------------------------------------+ |
|   | Ivory CPU / Guest FEP Kernel Execution Loop                                 | |
|   | (IFEP-Kernel prompt loop, command reader, and display emitter)              | |
|   +-----------------------------------------------------------------------------+ |
+-----------------------------------------------------------------------------------+
```

---

### 3.2 Component 1: RAII Raw Mode Management (`RawTerminalGuard`)

When running in an interactive terminal, the host operating system's TTY line discipline must be placed into raw/non-canonical mode so that:
1. Keystrokes are delivered immediately upon keypress without waiting for Enter.
2. Local host echoing is disabled (the guest FEP echoes typed characters back across `display_queue`, so host echoing causes double characters).
3. The original terminal state is unconditionally restored on exit.

```rust
use std::io::IsTerminal;

pub struct RawTerminalGuard {
    is_raw: bool,
    orig_termios: Option<libc::termios>,
}

impl RawTerminalGuard {
    /// Enter raw mode if stdin is an authentic TTY.
    pub fn enter() -> std::io::Result<Self> {
        let is_tty = std::io::stdin().is_terminal();
        if !is_tty {
            return Ok(Self {
                is_raw: false,
                orig_termios: None,
            });
        }

        unsafe {
            let mut termios: libc::termios = std::mem::zeroed();
            if libc::tcgetattr(libc::STDIN_FILENO, &mut termios) != 0 {
                return Err(std::io::Error::last_os_error());
            }
            let orig = termios;

            // Non-canonical, no echo, 8-bit clean
            termios.c_lflag &= !(libc::ICANON | libc::ECHO | libc::ECHOE | libc::ECHOK | libc::ECHONL | libc::IEXTEN);
            termios.c_iflag &= !(libc::IXON | libc::ICRNL | libc::INLCR | libc::IGNCR);
            termios.c_cflag |= libc::CS8;
            termios.c_cc[libc::VMIN] = 1;
            termios.c_cc[libc::VTIME] = 0;

            if libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, &termios) != 0 {
                return Err(std::io::Error::last_os_error());
            }

            Ok(Self {
                is_raw: true,
                orig_termios: Some(orig),
            })
        }
    }

    pub fn is_raw(&self) -> bool {
        self.is_raw
    }
}

impl Drop for RawTerminalGuard {
    fn drop(&mut self) {
        if let Some(ref orig) = self.orig_termios {
            unsafe {
                let _ = libc::tcsetattr(libc::STDIN_FILENO, libc::TCSANOW, orig);
            }
        }
    }
}
```

---

### 3.3 Component 2: Non-Blocking Stdin Ingestion (`NonBlockingStdinReader`)

To prevent blocking the CPU execution loop, a background thread handles reading from `std::io::stdin()`.

```rust
pub enum StdinEvent {
    Byte(u8),
    Eof,
}

pub struct NonBlockingStdinReader {
    receiver: std::sync::mpsc::Receiver<StdinEvent>,
}

impl NonBlockingStdinReader {
    pub fn spawn() -> Self {
        let (tx, rx) = std::sync::mpsc::channel();
        std::thread::Builder::new()
            .name("stdin-reader".into())
            .spawn(move || {
                let mut stdin = std::io::stdin();
                let mut buf = [0u8; 64];
                loop {
                    match stdin.read(&mut buf) {
                        Ok(0) => {
                            let _ = tx.send(StdinEvent::Eof);
                            break;
                        }
                        Ok(n) => {
                            for &b in &buf[..n] {
                                if tx.send(StdinEvent::Byte(b)).is_err() {
                                    return; // Main thread dropped receiver
                                }
                            }
                        }
                        Err(e) if e.kind() == std::io::ErrorKind::Interrupted => continue,
                        Err(_) => {
                            let _ = tx.send(StdinEvent::Eof);
                            break;
                        }
                    }
                }
            })
            .expect("Failed to spawn stdin reader thread");

        Self { receiver: rx }
    }

    pub fn try_recv(&self) -> Option<StdinEvent> {
        self.receiver.try_recv().ok()
    }
}
```

---

### 3.4 Component 3: Character Translation & Flow-Controlled Gating

The keystrokes received from the reader are mapped into authentic Symbolics character codes and gated onto `ColdLoadChannel`:

#### Key Mapping Table
| Input Key / Byte | Raw Byte | Translated LispM Key | Octal Code | Action / Semantics |
|---|---|---|---|---|
| Enter / Return | `0x0D` (`\r`) | `SK_RETURN` | `0o215` (141) | Executes current FEP command line |
| Linefeed | `0x0A` (`\n`) | `SK_RETURN` | `0o215` (141) | Executes current FEP command line |
| Backspace / Rubout | `0x7F` (DEL) | `SK_RUBOUT` | `0o207` (135) | Erases previous character in command buffer |
| Backspace (Ctrl-H) | `0x08` (BS) | `SK_BACKSPACE` | `0o210` (136) | Moves cursor backward / rubout |
| Tab | `0x09` (`\t`) | `SK_TAB` | `0o211` (137) | Invokes FEP command name completion |
| Escape | `0x1B` (ESC) | `SK_ESCAPE` | `0o237` (159) | Cancels input line / escape |
| Ctrl-C | `0x03` (ETX) | `SK_ABORT` | `0o221` (145) | Aborts currently executing command |
| Ctrl-] | `0x1D` (GS) | *None* | *Exit* | Emergency escape sequence to exit emulator |
| ASCII printable | `0x20..=0x7E` | Same ASCII | `0o040..=0o176` | Inserted directly into command buffer |

#### Gated Injection Engine
Keystrokes are buffered in `cold_load.pending_keys` and dispatched into `keyboard_queue` only when the flow control gating predicate is satisfied:
```rust
impl ColdLoadChannel {
    /// Step gated injection from pending_keys into keyboard_queue
    pub fn pump_pending_input(&mut self, bus: &mut SystemBus) {
        let comm_base = Address(EMB_COMM_AREA_ADDRESS);
        let fep_stat_word = bus.read_word(comm_base + slot::FEP_STATUS).data();
        let status = FepCommStatus::from_u32(fep_stat_word);

        // Flow control gating: must be Running, not busy, not in error, and queue must have space
        if status.status != FEPStatus::Running || status.busy || status.error {
            return;
        }

        while let Some(&ch) = self.pending_keys.front() {
            if self.keyboard_queue.space(bus) == 0 {
                break;
            }

            let lispm_code = ascii_to_lispm_ux(ch);
            if self.send_cold_load_key_with_modifiers(bus, lispm_code, 0) {
                self.pending_keys.pop_front();
            } else {
                break;
            }
        }
    }
}
```

---

### 3.5 Component 4: Display Output Stream Demultiplexer & Stdout Flushing

In raw terminal mode, standard Unix newlines (`\n`) must be expanded to carriage-return + newline (`\r\n`) to prevent staircasing. Opcodes from `display_queue` map directly to standard ANSI/VT100 escape sequences:

```rust
impl ColdLoadChannel {
    pub fn process_display_word_streaming(&mut self, word_val: u32, is_raw_tty: bool) {
        self.accumulator.record_raw_word(word_val);
        let packet = DisplayPacket::decode(word_val);

        match packet.opcode {
            ColdLoadOpcode::DrawChar => {
                let lispm_code = packet.arg & 0xFF;
                let ch = lispm_to_ascii_char(lispm_code);

                if self.lozenged_characters_left > 0 {
                    self.lozenged_characters_left -= 1;
                    self.terminal.draw_lozenged_char(ch);
                    if self.print_to_stdout {
                        print!("[{ch}]");
                    }
                } else {
                    self.terminal.draw_char(ch);
                    if self.print_to_stdout {
                        if is_raw_tty && ch == '\n' {
                            print!("\r\n");
                        } else {
                            print!("{ch}");
                        }
                    }
                }
                self.accumulator.append_char(ch);
            }
            ColdLoadOpcode::SetCursorpos => {
                let raw_x = (packet.arg & 0xFFF) as usize;
                let raw_y = ((packet.arg >> 12) & 0xFFF) as usize;
                let x = raw_x / (self.character_width as usize).max(1);
                let y = raw_y / (self.line_height as usize).max(1);
                self.terminal.set_cursor(x, y);
            }
            ColdLoadOpcode::ClearRestOfLine => {
                self.terminal.clear_rest_of_line();
                if self.print_to_stdout {
                    print!("\x1b[K"); // ANSI clear from cursor to end of line
                }
            }
            ColdLoadOpcode::ClearRestOfWindow => {
                self.terminal.clear_rest_of_window();
                if self.print_to_stdout {
                    print!("\x1b[J"); // ANSI clear screen below cursor
                }
            }
            ColdLoadOpcode::LozengedChar => {
                let lispm_code = packet.arg & 0xFF;
                let ch = lispm_to_ascii_char(lispm_code);
                self.terminal.draw_lozenged_char(ch);
                self.accumulator.append_char(ch);
                if self.print_to_stdout {
                    print!("[{ch}]");
                }
            }
            ColdLoadOpcode::Beep => {
                self.terminal.beep();
                self.beep_count += 1;
                if self.print_to_stdout {
                    print!("\x07"); // ASCII Bell
                }
            }
            _ => {}
        }
    }
}
```
Flushing is performed on every poll cycle where display words were consumed:
```rust
let _ = std::io::stdout().flush();
```

---

### 3.6 Component 5: Prompt Synchronization & Execution Loop Integration in `main.rs`

The execution loop in `main.rs` is restructured into a clean multi-mode architecture:

```rust
// 1. Determine execution mode
let is_live_streaming = is_coprocessor && !args.gui && args.send_command.is_none() && continuous;

if is_live_streaming {
    // ------------------------------------------------------------------------
    // Live Interactive Terminal Streaming Mode
    // ------------------------------------------------------------------------
    let raw_guard = RawTerminalGuard::enter().ok();
    let stdin_reader = NonBlockingStdinReader::spawn();
    let is_raw = raw_guard.as_ref().map(|g| g.is_raw()).unwrap_or(false);

    if is_raw {
        eprintln!("[*] Interactive Cold Load Console connected (Raw TTY).");
        eprintln!("[*] Press Ctrl-] or Ctrl-C to disconnect.\n");
    } else {
        eprintln!("[*] Non-interactive Cold Load Console streaming active.\n");
    }

    const STDIN_POLL_CADENCE: usize = 64;
    let mut step_count = 0;

    loop {
        if dbg.is_interrupted() {
            break;
        }

        // Poll host stdin every 64 instruction steps
        if step_count % STDIN_POLL_CADENCE == 0 {
            while let Some(ev) = stdin_reader.try_recv() {
                match ev {
                    StdinEvent::Byte(0x1D) => { // Ctrl-]
                        dbg.interrupt_handle.interrupt();
                        break;
                    }
                    StdinEvent::Byte(0x03) => { // Ctrl-C
                        dbg.interrupt_handle.interrupt();
                        break;
                    }
                    StdinEvent::Byte(b) => {
                        let ch = if b == 0x0D { '\n' } else { b as char };
                        if let Some(ref mut ls) = dbg.life_support {
                            ls.cold_load.inject_keystroke(ch);
                        }
                    }
                    StdinEvent::Eof => {
                        // EOF reached on pipe or redirect
                        break;
                    }
                }
            }
        }

        match dbg.step_instruction() {
            Ok(hit_bp) => {
                if hit_bp { break; }
            }
            Err(_) => {
                if dbg.cpu.state.halted { break; }
            }
        }

        if dbg.cpu.state.halted {
            break;
        }

        step_count += 1;
    }

    // Explicitly drop raw_guard to restore terminal before printing exit messages
    drop(raw_guard);
    eprintln!("\n[*] Cold Load Console session ended. Total cycles: {}", dbg.cpu.state.cycle_count);

} else if let Some(cmd) = &args.send_command {
    // ------------------------------------------------------------------------
    // Scripted Autoboot Command Execution Mode
    // ------------------------------------------------------------------------
    // Waits for FEP> prompt, injects cmd via flow control gating, drains output
} else {
    // ------------------------------------------------------------------------
    // Batch or Continuous Stepping Mode
    // ------------------------------------------------------------------------
}
```

---

## 4. Dual Environment Operation (Interactive TTY vs Automated Headless Pipelines)

| Operational Requirement | Interactive Terminal Mode (`is_terminal() == true`) | Automated Headless Pipeline (`is_terminal() == false`) |
|---|---|---|
| **Terminal Raw Mode** | Active (`RawTerminalGuard` disables `ICANON` and `ECHO`) | Bypassed (Stdin processed line-by-line or stream) |
| **Stdin Source** | Real human typing at keyboard | Pipe (`echo "..." \| xl1200-emu`), script, or file |
| **Newline Translation** | `\r` (0x0D) normalized to `\n` (`SK_RETURN`) | `\n` passed directly |
| **Stdout Formatting** | `\r\n` newline expansion, ANSI escape codes (`\x1b[K`) | Standard stream output |
| **Emulator Logging** | Heartbeats suppressed to preserve clean console | Diagnostics directed to stderr |
| **Termination Trigger** | Ctrl-C, Ctrl-], or guest CPU halt | Stdin EOF, command completion, or cycle limit |

---

## 5. Concrete Code Modifications Plan

### 5.1 New File: `crates/xl1200-emu/src/terminal.rs`
1. `RawTerminalGuard`: RAII termios wrapper using `libc`.
2. `NonBlockingStdinReader`: Threaded reader with `mpsc::channel`.
3. `StdinEvent`: `Byte(u8)`, `Eof`.
4. Re-export `TerminalState`, `Cell`, `TERM_COLS`, `TERM_ROWS` for unified namespace.

### 5.2 Modifications to `crates/xl1200-emu/src/life_support/cold_load.rs`
1. Extend `ColdLoadChannel::poll`:
   - Replace MacIvory `send_char` call with gated `send_char_gated` using `ascii_to_lispm_ux`.
   - Add `raw_tty_mode: bool` field to format `\r\n` correctly during streaming.
2. Flush `stdout` after draining all queued display words.

### 5.3 Modifications to `crates/xl1200-emu/src/main.rs`
1. Add interactive streaming branch when `--no-gui` is selected without `--send-command`.
2. Integrate `RawTerminalGuard` and `NonBlockingStdinReader`.
3. Silence heartbeat logging during streaming to avoid display corruption.
4. Route FEP console output to `stdout` and emulator control messages to `stderr`.

### 5.4 Modifications to `crates/xl1200-emu/src/lib.rs`
1. Expose `pub mod terminal;`.
2. Re-export `terminal::{RawTerminalGuard, NonBlockingStdinReader, StdinEvent}`.

---

## 6. Anti-Cheating & Architectural Integrity Compliance (§ 6)

The design strictly obeys AGENTS.md § 6:
1. **Zero Synthetic Guest Instructions**: Input bytes are delivered exclusively into physical shared memory (`keyboard_input_queue` at `0o001012080`). No fake bootloaders or opcode injectors are used.
2. **Zero Mock String Emitters**: Output displayed to host terminal is decoded solely from authentic 32-bit display packets emitted by the guest FEP kernel into `display_output_queue` (`0o001012200`).
3. **Genuine Bus Memory Transactions**: Asserts truthful `put_index`, `take_index`, and `ColdLoadInputSignal` updates across the system bus.

---

## 7. Conclusion & Next Steps

This architecture provides a complete, robust, and authentic live terminal streaming engine for Milestone 4. Implementers can directly construct `terminal.rs`, extend `cold_load.rs`, and update `main.rs` to fulfill Requirement R4 and Acceptance Criteria with zero regressions across the workspace test suite.
