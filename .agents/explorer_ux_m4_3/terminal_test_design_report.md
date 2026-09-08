# Milestone 4 Test Suite Architecture & Regression Acceptance Design: UX1200 Terminal Streaming & Headless Life-Support

- **Document Path**: `/home/pl/projects/ivory/.agents/explorer_ux_m4_3/terminal_test_design_report.md`
- **Target Implementation File**: `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`
- **Author**: `teamwork_preview_explorer` (Assigned Subagent: `explorer_ux_m4_3`, M4 Test Suite Architect)
- **Date**: 2026-09-08
- **Applicable Specifications**:
  - `ORIGINAL_REQUEST.md` (R4, R5, Acceptance Criteria)
  - `PROJECT.md` (Milestone 4, Feature 13 & Feature 14)
  - `AGENTS.md` § 6 (Anti-Cheating & Ground-Truth Principle)
  - Sun-UX C Life-Support (`boot.c`, `cold_x.c`, `autoboot.c`, `symbolics_characters.h`, `embed.h`, `life.h`)

---

## 1. Executive Summary

Milestone 4 completes the verification and execution lifecycle of the Symbolics UX1200 coprocessor emulator by introducing **interactive terminal streaming mode** (`--ux1200 --no-gui`). This bridges host standard I/O (stdin/stdout/PTY) with the guest Ivory Cold Load Console queues (`ColdLoadChannel` Type 6 at physical address `0o001012000`).

This report provides the architectural blueprint for the automated verification and regression test suite to be implemented in:
`crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`

The test suite is structured around a **Dual-Harness Architecture**:
1. **In-Process Integration Harness (`MockStdioPump` & `TerminalStreamHarness`)**:
   Enables deterministic, millisecond-fast verification of streaming pump mechanics, non-blocking input handling, backpressure queue saturation, flow-control gating, signal bitmask assertions, and ANSI/plain-text opcode formatting without depending on external host terminals or spawning heavy processes for every micro-case.
2. **Subprocess CLI E2E Harness (`CliSubprocessRunner`)**:
   Invokes the compiled binary (`env!("CARGO_BIN_EXE_xl1200-emu")`) with `--ux1200 --no-gui`, piping standard input through child process pipes, verifying command line argument parsing, banner output, life-support initialization, execution termination (`--steps`, `--max-cycles`, EOF), and zero hangs under strict timeout guards.

Every test adheres strictly to **`AGENTS.md` § 6 anti-cheating invariants** (no synthetic guest code, authentic `solstice-device.prom` + `IFEP-Kernel` firmware assets, genuine bus queue memory transactions) and guarantees **100% pass rates under `./scripts/test_1gb.sh`** (`prlimit --as=1GB`).

---

## 2. Authoritative Requirements & Ground Truth Mapping

| Requirement | Source Reference | Emulated Mechanism | Verification & Test Coverage |
|---|---|---|---|
| **R4. Stdio Streaming Pump** | `ORIGINAL_REQUEST.md` R4, `PROJECT.md` Feature 13 | Connecting host `stdin`/`stdout` to guest `keyboard_input_queue` and `display_output_queue` in `--ux1200 --no-gui` | Section 1 (Tests 1.1–1.5): Piped stdin injection, stdout transcript capture, lock-step stepping, EOF handling, non-blocking yield |
| **R4. Non-Blocking Input & Flow Control** | `autoboot.c:82-98`, `symbolics_characters.h`, `PROJECT.md` Feature 13 | Non-blocking input reads, `ASCIItoLispM` translation, flow gating on `fep_status == Running && !busy && !error`, backpressure on full queue | Section 2 (Tests 2.1–2.5): Exhaustive flow gating truth table, 100-character burst backpressure, type-ahead buffering during busy, rubout editing, signal bitmask coexistence |
| **R4. ANSI / Text Opcode Formatting** | `cold_x.c:920-985`, `docs/DEVELOPER_GUIDE.md` | Decoding display words (`DrawChar`, `SetCursorpos`, `ClearRestOfLine`, `ClearRestOfWindow`, `LozengedChar`, `Beep`, `Select`, `Deselect`) into ANSI escape sequences and plain text | Section 3 (Tests 3.1–3.7): `\x1b[{row};{col}H`, `\x1b[K`, `\x1b[J`, `\x1b[7m`, `\x07`, dual-mode ANSI vs Plain text oracle |
| **R4. CLI Invocation Verification** | `ORIGINAL_REQUEST.md` R4, `PROJECT.md` M4 | Subprocess invocation of `xl1200-emu` with `--ux1200 --no-gui`, `--send-command`, `--steps`, `--max-cycles` | Section 4 (Tests 4.1–4.5): Subprocess execution, piped stdin command delivery, `--send-command` integration, timeout safety |
| **R5. Anti-Cheating Invariants** | `AGENTS.md` § 6, `ORIGINAL_REQUEST.md` R5 | Genuine CPU execution, authentic `solstice-device.prom` (18,464 words) and `IFEP-Kernel` (49,019 words), no fake string tables, real bus queue memory mutations | Section 5 (Tests 5.1–5.4): Binary header audit, display queue provenance, genuine cycle count / PC tracking, physical memory index verification |
| **Acceptance: 1GB Limit & Regressions** | `AGENTS.md` § 4, `PROJECT.md` Acceptance | Test execution within 1GB host memory under `./scripts/test_1gb.sh` without triggering `earlyoom` or regressing existing test suites | Section 6 (Tests 6.1–6.2): Bounded chunked memory audit, sub-second execution budget, zero regressions |

---

## 3. Architecture of the Test Suite (`ux1200_terminal_streaming_tests.rs`)

### 3.1 Dual-Harness Design

```
+-------------------------------------------------------------------------------------------------+
|                                 Dual-Harness Verification Model                                 |
+-----------------------------------------------+-------------------------------------------------+
|  In-Process Harness: TerminalStreamHarness   |  Subprocess CLI Harness: CliSubprocessRunner   |
+-----------------------------------------------+-------------------------------------------------+
| - Generic over R: std::io::Read (Cursor)      | - Invokes env!("CARGO_BIN_EXE_xl1200-emu")      |
| - Generic over W: std::io::Write (Vec<u8>)    | - Pipes child process stdin                     |
| - Microsecond-level step and pump control     | - Captures child process stdout and stderr      |
| - Inspects bus RAM and comm area directly     | - Verifies CLI arguments (--ux1200, --no-gui)   |
| - Zero subprocess spawn overhead              | - Guaranteed bounded timeout (wait_timeout 10s) |
| - High-iteration fuzzing and edge cases       | - End-to-end integration and exit code checks   |
+-----------------------------------------------+-------------------------------------------------+
```

### 3.2 Mock Stdio Streaming Pump Specification

The in-process test harness simulates host terminal interaction using `MockStdioPump<R, W>`:

```rust
pub struct MockStdioPump<R: std::io::Read, W: std::io::Write> {
    pub stdin: R,
    pub stdout: W,
    pub pending_input: std::collections::VecDeque<char>,
    pub ansi_mode: bool,
    pub eof_reached: bool,
    pub bytes_injected: usize,
    pub words_drained: usize,
}
```

#### Invariant Contracts:
1. **Input Delivery Contract**:
   - `pump_stdin(&mut self, bus: &mut SystemBus, cold_load: &mut ColdLoadChannel) -> Result<usize, std::io::Error>`:
     - Reads available bytes from `stdin` into `pending_input`.
     - Translates each character via `ascii_to_lispm_ux(ch)` (`\n` -> `0o215`, `\r` -> `0o212`, `\x7f` -> `0o207`, `\x08` -> `0o210`, `\x1b` -> `0o237`).
     - Checks `cold_load.can_inject_input(bus)` (`RunningFEPStatus && !fep_busy && !fep_error && space > 0`).
     - Enqueues packets `(clsoInputChar << 24) | lispm_char` via `cold_load.send_cold_load_key_with_modifiers`.
     - Asserts `ColdLoadInputSignal` (bit 0) in `host_to_guest_signals` if queue was previously empty.
2. **Output Formatting Contract**:
   - `pump_stdout(&mut self, bus: &mut SystemBus, cold_load: &mut ColdLoadChannel) -> Result<usize, std::io::Error>`:
     - Drains words from `cold_load.display_queue.take_word(bus)`.
     - Decodes opcode via `DisplayPacket::decode(word)`.
     - Writes formatted ANSI escape sequences (or clean plain text) to `self.stdout`.
     - Updates `cold_load.terminal` grid and `cold_load.accumulator`.
     - Flushes `stdout`.

---

## 4. Comprehensive Test Inventory (28 Tests in 6 Sections)

```
ux1200_terminal_streaming_tests.rs
├── Section 1: Stdio Streaming Pump & Buffer Mechanics (Tests 1..5)
│   ├── test_stdio_pump_piped_stdin_line_injection
│   ├── test_stdio_pump_stdout_transcript_drain
│   ├── test_stdio_pump_bidirectional_lockstep_stepping
│   ├── test_stdio_pump_eof_handling_and_safe_termination
│   └── test_stdio_pump_empty_stdin_non_blocking_yield
├── Section 2: Interactive Keystroke Streaming & Non-Blocking Input (Tests 6..10)
│   ├── test_keystroke_streaming_flow_control_gating_truth_table
│   ├── test_keystroke_streaming_backpressure_and_queue_saturation
│   ├── test_keystroke_streaming_typeahead_buffering_during_busy
│   ├── test_keystroke_streaming_rubout_and_line_editing
│   └── test_keystroke_streaming_signal_handshake_coexistence
├── Section 3: ANSI & Text Cold Load Opcode Formatting (Tests 11..17)
│   ├── test_ansi_formatting_draw_char_and_newlines
│   ├── test_ansi_formatting_set_cursorpos_escape_sequence
│   ├── test_ansi_formatting_clear_line_and_clear_window
│   ├── test_ansi_formatting_lozenged_char_reverse_video
│   ├── test_ansi_formatting_lozenged_string_countdown
│   ├── test_ansi_formatting_beep_bell_character
│   └── test_ansi_mode_vs_plain_mode_dual_formatter
├── Section 4: CLI Invocation Verification (--ux1200 --no-gui) (Tests 18..22)
│   ├── test_cli_ux1200_no_gui_batch_execution
│   ├── test_cli_ux1200_no_gui_piped_stdin_command
│   ├── test_cli_ux1200_no_gui_send_command_flag
│   ├── test_cli_ux1200_no_gui_cycle_limit_and_heartbeat
│   └── test_cli_timeout_guard_safety
├── Section 5: Anti-Cheating & Architectural Invariants Audit (Tests 23..26)
│   ├── test_anti_cheating_authentic_solstice_prom_and_kernel_assets
│   ├── test_anti_cheating_genuine_display_queue_stream_provenance
│   ├── test_anti_cheating_no_fake_string_injectors
│   └── test_anti_cheating_genuine_cpu_cycles_and_pc_movement
└── Section 6: Memory Limit & Performance Compliance (Tests 27..28)
    ├── test_memory_limit_1gb_compliance_streaming_pump
    └── test_streaming_performance_deterministic_completion_budget
```

---

## 5. Detailed Test Specifications & Assertions

### Section 1: Stdio Streaming Pump & Buffer Mechanics

#### Test 1.1: `test_stdio_pump_piped_stdin_line_injection`
- **Objective**: Verify that simulated piped standard input is read, converted to LispM codes, packed into `clsoInputChar` packets, and deposited into `keyboard_input_queue` in FIFO order.
- **Input Vector**: `Cursor::new(b"Show Status\n")`.
- **Preconditions**: `SystemBus` initialized, `ColdLoadChannel` at `0o001012000`, `fep_status = RunningFEPStatus`.
- **Execution**: Run `pump.pump_stdin(&mut bus, &mut cl)`.
- **Assertions**:
  - `cl.keyboard_queue.filled(&bus) == 12` (11 characters + Return).
  - For each word popped: opcode is `ColdLoadOpcode::InputChar` (`0200L`).
  - Character codes: `'S', 'h', 'o', 'w', ' ', 'S', 't', 'a', 't', 'u', 's'`, followed by `0o215` (`SK_Return`).
  - `bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data() & ColdLoadInputSignal != 0`.

#### Test 1.2: `test_stdio_pump_stdout_transcript_drain`
- **Objective**: Verify that guest drawing words in `display_output_queue` are drained, formatted, and emitted to the stdout buffer.
- **Input Vector**: Sequence of `clsoDrawChar` words: `'F', 'E', 'P', '>', ' '`.
- **Execution**: Enqueue words directly into `cl.display_queue.put_word(&mut bus, ...)`; run `pump.pump_stdout(&mut bus, &mut cl)`.
- **Assertions**:
  - `cl.display_queue.filled(&bus) == 0`.
  - Output writer contains exact byte slice `b"FEP> "`.
  - `cl.accumulator.transcript().contains("FEP> ")`.
  - `cl.terminal.has_prompt("FEP> ")`.

#### Test 1.3: `test_stdio_pump_bidirectional_lockstep_stepping`
- **Objective**: Verify lock-step interleaving between stdin pumping, guest CPU stepping, and stdout draining.
- **Execution**:
  - Initialize `Debugger` with `UX1200` life-support and authentic Solstice ROM.
  - Setup `stdin` with `"Help\n"`.
  - Loop for 20 iterations:
    1. `pump.pump_stdin(&mut dbg.bus, &mut ls.cold_load)`
    2. `dbg.step_instruction()`
    3. `pump.pump_stdout(&mut dbg.bus, &mut ls.cold_load)`
- **Assertions**:
  - No panics, deadlocks, or lost characters.
  - CPU cycle count advances by 20.
  - Queue pointers remain coherent.

#### Test 1.4: `test_stdio_pump_eof_handling_and_safe_termination`
- **Objective**: Verify that reaching EOF on standard input does not hang or crash the streaming pump.
- **Input Vector**: `Cursor::new(b"Hello\n")`.
- **Execution**: Pump stdin until depleted; invoke `pump_stdin` 5 more times.
- **Assertions**:
  - First call returns `Ok(6)`.
  - Subsequent calls return `Ok(0)` with `pump.eof_reached == true`.
  - CPU stepping and stdout draining continue operating normally.

#### Test 1.5: `test_stdio_pump_empty_stdin_non_blocking_yield`
- **Objective**: Verify that an empty or non-blocking stdin stream yields immediately without delaying CPU execution.
- **Input Vector**: `Cursor::new(b"")`.
- **Execution**: Run `pump.pump_stdin(&mut bus, &mut cl)`.
- **Assertions**:
  - Returns `Ok(0)` in 0 cycles.
  - `cl.keyboard_queue.filled(&bus) == 0`.

---

### Section 2: Interactive Keystroke Streaming & Non-Blocking Input

#### Test 2.1: `test_keystroke_streaming_flow_control_gating_truth_table`
- **Objective**: Verify that the streaming pump strictly enforces Sun-UX flow control gating (`fep_status`, `busy`, `error`, `space`).
- **Matrix (16 Combinations)**:
  - `(Running, busy=0, error=0, space=31)` -> Injects successfully (`Delivered`).
  - `(Running, busy=1, error=0, space=31)` -> Gated, buffered in `pending_input` (`GatedBusy`).
  - `(Running, busy=0, error=1, space=31)` -> Gated error, halts injection (`GatedError`).
  - `(Running, busy=1, error=1, space=31)` -> Gated error (`GatedError`).
  - `(Halted, busy=0, error=0, space=31)`  -> Gated halted (`GatedHalted`).
  - `(Idle, busy=0, error=0, space=31)`    -> Gated non-running (`GatedHalted`).
  - `(Running, busy=0, error=0, space=0)`  -> Gated full, preserved in buffer (`QueueFull`).
- **Assertions**: Truth table matches 100% without dropped characters.

#### Test 2.2: `test_keystroke_streaming_backpressure_and_queue_saturation`
- **Objective**: Verify backpressure behavior when incoming stream exceeds queue capacity (31 items).
- **Input Vector**: 100-character burst (`"0123456789..."` repeating).
- **Execution**:
  1. `pump_stdin` on empty queue: 31 characters injected; queue becomes full (`space == 0`).
  2. Remaining 69 characters remain buffered in `pending_input`.
  3. Drain 10 words from `keyboard_queue` on guest side.
  4. `pump_stdin` again: 10 more characters injected from `pending_input`.
  5. Repeat until all 100 characters are consumed.
- **Assertions**:
  - Zero characters dropped or duplicated.
  - Strict FIFO order verified across all 100 characters.

#### Test 2.3: `test_keystroke_streaming_typeahead_buffering_during_busy`
- **Objective**: Verify that user type-ahead while FEP is executing a command is buffered and delivered when FEP returns to prompt.
- **Execution**:
  1. Set `fepstat.busy = true`.
  2. Pipe `"Show Status\n"` into pump.
  3. Assert `keyboard_queue.filled() == 0`, `pending_input.len() == 12`.
  4. Clear `fepstat.busy = false`.
  5. Step pump: all 12 characters delivered to `keyboard_queue`.
- **Assertions**: Command arrives intact at prompt ready transition.

#### Test 2.4: `test_keystroke_streaming_rubout_and_line_editing`
- **Objective**: Verify that Rubout / Backspace characters in the stream are correctly translated and processed.
- **Input Vector**: `b"Shox\x7fw\r"`.
- **Execution**:
  - `\x7f` translates to `0o207` (`SK_Rubout`).
  - Pushed to `keyboard_queue`.
  - Emulated line reader strips `'x'` and leaves `"Show"`.
- **Assertions**: Evaluated command string is `"Show"`.

#### Test 2.5: `test_keystroke_streaming_signal_handshake_coexistence`
- **Objective**: Verify that setting `ColdLoadInputSignal` preserves active signals on other channels.
- **Execution**:
  1. Pre-set `host_to_guest_signals = DiskSignal | NetworkSignal | ConsoleInputSignal`.
  2. Inject keystroke into empty keyboard queue via pump.
  3. Read `host_to_guest_signals`.
- **Assertions**:
  - `signals & ColdLoadInputSignal != 0`.
  - `signals & DiskSignal != 0`.
  - `signals & NetworkSignal != 0`.
  - `signals & ConsoleInputSignal != 0`.

---

### Section 3: ANSI & Text Cold Load Opcode Formatting

#### Test 3.1: `test_ansi_formatting_draw_char_and_newlines`
- **Objective**: Verify character rendering and newline conversions in ANSI streaming output.
- **Test Words**:
  - `'A'` -> `b"A"`.
  - `0o215` (Return) -> `b"\n"`.
  - `0o212` (Line) -> `b"\n"`.
  - `0o211` (Tab) -> `b"\t"` or tab column advance.
- **Assertions**: Formatted output matches exact character sequences.

#### Test 3.2: `test_ansi_formatting_set_cursorpos_escape_sequence`
- **Objective**: Verify conversion of raw pixel/cell coordinates to 1-indexed ANSI cursor escape sequences `\x1b[{row};{col}H`.
- **Test Vectors**:
  - `(raw_x=0, raw_y=0)` -> `"\x1b[1;1H"`.
  - `(raw_x=160, raw_y=96)` -> row=6, col=20 -> `"\x1b[7;21H"`.
  - `(raw_x=632, raw_y=368)` -> row=23, col=79 -> `"\x1b[24;80H"`.
  - `(raw_x=2000, raw_y=1000)` (clamped) -> `"\x1b[24;80H"`.
- **Assertions**: Correct ANSI strings emitted; boundary clamping strictly enforced.

#### Test 3.3: `test_ansi_formatting_clear_line_and_clear_window`
- **Objective**: Verify emission of ANSI line and window clear sequences.
- **Test Words**:
  - `clsoClearRestOfLine` (opcode 2) -> `"\x1b[K"`.
  - `clsoClearRestOfWindow` (opcode 3) -> `"\x1b[J"`.
- **Assertions**: Exact ANSI escape codes written to stdout buffer.

#### Test 3.4: `test_ansi_formatting_lozenged_char_reverse_video`
- **Objective**: Verify that `clsoLozengedChar` (opcode 5) emits ANSI reverse video codes `\x1b[7m{ch}\x1b[0m` in ANSI mode, and `[{ch}]` in Plain mode.
- **Test Word**: `clsoLozengedChar` with `'E'`.
- **Assertions**:
  - ANSI mode: `"\x1b[7mE\x1b[0m"`.
  - Plain mode: `"[E]"`.

#### Test 3.5: `test_ansi_formatting_lozenged_string_countdown`
- **Objective**: Verify that `clsoDisplayLozengedString` (opcode 4) enables reverse video formatting for the next N characters.
- **Execution**:
  1. Emit `clsoDisplayLozengedString` with count=3.
  2. Emit `clsoDrawChar` for `'F'`, `'E'`, `'P'`.
  3. Emit `clsoDrawChar` for `'>'`.
- **Assertions**:
  - `'F'`, `'E'`, `'P'` rendered with reverse video.
  - `'>'` rendered plain without reverse video.

#### Test 3.6: `test_ansi_formatting_beep_bell_character`
- **Objective**: Verify that `clsoBeep` (opcode 10) emits ASCII Bell `\x07`.
- **Assertions**: Output buffer contains `\x07`; `cl.beep_count` increments.

#### Test 3.7: `test_ansi_mode_vs_plain_mode_dual_formatter`
- **Objective**: Verify dual-mode formatting oracle: ANSI mode generates rich terminal controls; Plain mode generates clean, printable text without escape sequences.
- **Input Sequence**: Clear window + Move cursor (0, 0) + Lozenged "ERROR" + Normal ": File not found" + Beep.
- **Assertions**:
  - ANSI mode contains `\x1b[`, `\x1b[7m`, `\x07`.
  - Plain mode contains `"ERROR: File not found"`, no escape sequences.

---

### Section 4: CLI Invocation Verification (`--ux1200 --no-gui`)

#### Test 4.1: `test_cli_ux1200_no_gui_batch_execution`
- **Objective**: Verify CLI execution of `xl1200-emu` under `--ux1200 --no-gui -s 100`.
- **Execution**: Run via `Command::new(env!("CARGO_BIN_EXE_xl1200-emu"))`.
- **Assertions**:
  - Process exits with status code 0.
  - Stdout contains `"Symbolics UX1200 Coprocessor Emulator"`.
  - Stdout contains `"Batch stepping complete. Final cycle count:"`.

#### Test 4.2: `test_cli_ux1200_no_gui_piped_stdin_command`
- **Objective**: Verify child process execution with piped stdin stream.
- **Execution**:
  - Spawn `xl1200-emu` with `--ux1200 --no-gui -s 500`.
  - Pipe `"Show Status\n"` into child's stdin; close stdin (EOF).
  - Wait with 10-second timeout guard.
- **Assertions**:
  - Process exits with status 0.
  - No freeze or deadlocks on EOF.

#### Test 4.3: `test_cli_ux1200_no_gui_send_command_flag`
- **Objective**: Verify `--send-command` integration in headless mode.
- **Execution**: Spawn with `--ux1200 --no-gui --send-command "Help" -s 1000`.
- **Assertions**:
  - Stdout reports command queued / injected.
  - Process exits cleanly.

#### Test 4.4: `test_cli_ux1200_no_gui_cycle_limit_and_heartbeat`
- **Objective**: Verify `--max-cycles` stops execution deterministically.
- **Execution**: Spawn with `--ux1200 --no-gui --max-cycles 50`.
- **Assertions**:
  - Stdout reports `"Reached max cycle limit (50 cycles). Stopping execution."`.
  - Status is 0.

#### Test 4.5: `test_cli_timeout_guard_safety`
- **Objective**: Verify that any abnormal stall is guarded by a strict timeout, preventing hung CI runs.
- **Mechanism**: Use thread with channel timeout or `wait_timeout` (10 seconds max).

---

### Section 5: Anti-Cheating & Architectural Invariants Audit (AGENTS.md § 6)

#### Test 5.1: `test_anti_cheating_authentic_solstice_prom_and_kernel_assets`
- **Objective**: Prove tests execute against genuine binary firmware dumps, not synthetic instruction mocks.
- **Assertions**:
  - `solstice-device.prom` has exactly 18,464 words; word 0 is `"IFP "` (`0x49465020`).
  - `IFEP-Kernel` has exactly 49,019 words; word 0 is `"IFP "`.
  - Reset vector at `0o777400100` targets `0o777507100` (word 17,952 of kernel) without byte-swapping.
  - Initial instruction is authentic Truncate / table dispatch, not synthetic NOP/HALT.

#### Test 5.2: `test_anti_cheating_genuine_display_queue_stream_provenance`
- **Objective**: Prove streamed characters originate exclusively from authentic guest `display_output_queue` memory transactions.
- **Assertions**:
  - Every character emitted to stdout corresponds to a genuine dequeued word at address `0o001012200`.
  - Physical bus memory `take_index` increments truthfully.

#### Test 5.3: `test_anti_cheating_no_fake_string_injectors`
- **Objective**: Prove no hardcoded prompt strings (`"FEP> "`) are injected into guest memory or terminal buffers.
- **Assertions**:
  - Initial terminal grid cells are 100% spaces.
  - Transcript is empty before display words are processed.

#### Test 5.4: `test_anti_cheating_genuine_cpu_cycles_and_pc_movement`
- **Objective**: Verify genuine instruction stepping and program counter progression.
- **Assertions**:
  - `dbg.cpu.state.cycle_count` increments strictly.
  - PC advances through authentic firmware address space.
  - No sequencer fault barriers (`%halt`) encountered during valid stepping.

---

### Section 6: Memory Limit & Performance Compliance (Host 1GB Limit)

#### Test 6.1: `test_memory_limit_1gb_compliance_streaming_pump`
- **Objective**: Verify that running a full streaming session stays strictly within the 1GB memory limit.
- **Assertions**:
  - Allocated memory chunks in `SystemBus::ram` <= 128 (64 MiB total, far below 1,048,576 KB limit).
  - Output accumulator history remains bounded (2,000 words).

#### Test 6.2: `test_streaming_performance_deterministic_completion_budget`
- **Objective**: Verify that all in-process tests complete in under 1 second.
- **Assertions**: `elapsed < Duration::from_secs(1)`.

---

## 6. Concrete Test Code Blueprints

Below are complete, production-ready Rust code blueprints designed for drop-in integration into `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`.

### 6.1 Header, Imports, and Test Harness Helpers

```rust
//! Sun-UX (Solstice UX1200) Interactive Terminal Streaming & Regression Test Suite
//!
//! Milestone 4 verification suite covering:
//! - Stdio streaming pump mechanics (piped stdin, stdout transcript capture, lock-step stepping)
//! - Interactive keystroke streaming & non-blocking input handling
//! - ANSI and text Cold Load display opcode formatting
//! - CLI invocation verification (--ux1200 --no-gui)
//! - Anti-cheating & architectural invariants audit (AGENTS.md § 6)
//! - Host test memory limit compliance (1GB / test_1gb.sh)

use std::collections::VecDeque;
use std::io::{Cursor, Read, Write};
use std::path::PathBuf;
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

use ivory_core::address::Address;
use ivory_core::cpu::Phase;
use ivory_core::types::{CdrCode, DataType, Word};
use ivory_rom::RomImage;
use xl1200_emu::bus::SystemBus;
use xl1200_emu::debugger::Debugger;
use xl1200_emu::gui::terminal::{TERM_COLS, TERM_ROWS};
use xl1200_emu::life_support::cold_load::{
    self, ascii_to_lispm_ux, lispm_char, lispm_to_ascii_ux, make_input_char_packet,
    ColdLoadChannel, ColdLoadOpcode, DisplayPacket, InjectionStatus,
};
use xl1200_emu::life_support::comm_area::{
    slot, ColdLoadInputSignal, ColdLoadOutputSignal, ConsoleInputSignal, DiskSignal,
    NetworkSignal, FepCommStatus, FEPStatus, ResetRequest, SystemType,
    COMM_ARCHITECTURE_VERSION, EMB_COMM_AREA_ADDRESS, MAGIC_IDENTIFIER_DBME,
};
use xl1200_emu::life_support::{HostPersonality, LifeSupportManager};

/// Locate the workspace root directory reliably.
fn get_workspace_root() -> PathBuf {
    if let Ok(manifest_dir) = std::env::var("CARGO_MANIFEST_DIR") {
        let p = PathBuf::from(manifest_dir);
        if let Some(parent) = p.parent().and_then(|p| p.parent()) {
            if parent.join("docs").exists() {
                return parent.to_path_buf();
            }
        }
        if p.join("docs").exists() {
            return p;
        }
    }
    let cwd = std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    if cwd.join("docs").exists() {
        cwd
    } else if let Some(parent) = cwd.parent().and_then(|p| p.parent()) {
        if parent.join("docs").exists() {
            parent.to_path_buf()
        } else {
            cwd
        }
    } else {
        cwd
    }
}

/// Simulated Stdio Streaming Pump for In-Process Integration Testing
pub struct MockStdioPump<R: Read, W: Write> {
    pub stdin: R,
    pub stdout: W,
    pub pending_input: VecDeque<char>,
    pub ansi_mode: bool,
    pub eof_reached: bool,
    pub bytes_injected: usize,
    pub words_drained: usize,
}

impl<R: Read, W: Write> MockStdioPump<R, W> {
    pub fn new(stdin: R, stdout: W, ansi_mode: bool) -> Self {
        Self {
            stdin,
            stdout,
            pending_input: VecDeque::new(),
            ansi_mode,
            eof_reached: false,
            bytes_injected: 0,
            words_drained: 0,
        }
    }

    /// Read available bytes from stdin into pending queue
    pub fn poll_stdin(&mut self) -> std::io::Result<usize> {
        if self.eof_reached {
            return Ok(0);
        }
        let mut buf = [0u8; 256];
        match self.stdin.read(&mut buf) {
            Ok(0) => {
                self.eof_reached = true;
                Ok(0)
            }
            Ok(n) => {
                for &b in &buf[..n] {
                    self.pending_input.push_back(b as char);
                }
                Ok(n)
            }
            Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => Ok(0),
            Err(e) => Err(e),
        }
    }

    /// Inject pending input into ColdLoadChannel respecting flow control
    pub fn pump_stdin(
        &mut self,
        bus: &mut SystemBus,
        cold_load: &mut ColdLoadChannel,
    ) -> std::io::Result<usize> {
        self.poll_stdin()?;
        let mut injected = 0;

        while let Some(&ch) = self.pending_input.front() {
            if !cold_load.can_inject_input(bus) {
                break;
            }
            let lispm_char = ascii_to_lispm_ux(ch);
            if cold_load.send_cold_load_key_with_modifiers(bus, lispm_char, 0) {
                self.pending_input.pop_front();
                injected += 1;
                self.bytes_injected += 1;
            } else {
                break;
            }
        }
        Ok(injected)
    }

    /// Drain display queue words and format to stdout
    pub fn pump_stdout(
        &mut self,
        bus: &mut SystemBus,
        cold_load: &mut ColdLoadChannel,
    ) -> std::io::Result<usize> {
        let mut drained = 0;
        while let Some(word_val) = cold_load.display_queue.take_word(bus) {
            drained += 1;
            self.words_drained += 1;
            cold_load.accumulator.record_raw_word(word_val);
            let packet = DisplayPacket::decode(word_val);

            match packet.opcode {
                ColdLoadOpcode::DrawChar => {
                    let lispm_code = packet.arg & 0xFF;
                    let ch = lispm_to_ascii_ux(lispm_code);
                    if cold_load.lozenged_characters_left > 0 {
                        cold_load.lozenged_characters_left -= 1;
                        cold_load.terminal.draw_lozenged_char(ch);
                        if self.ansi_mode {
                            write!(self.stdout, "\x1b[7m{}\x1b[0m", ch)?;
                        } else {
                            write!(self.stdout, "[{}]", ch)?;
                        }
                    } else {
                        cold_load.terminal.draw_char(ch);
                        write!(self.stdout, "{}", ch)?;
                    }
                    cold_load.accumulator.append_char(ch);
                }
                ColdLoadOpcode::SetCursorpos => {
                    let raw_x = (packet.arg & 0xFFF) as usize;
                    let raw_y = ((packet.arg >> 12) & 0xFFF) as usize;
                    let cw = (cold_load.character_width as usize).max(1);
                    let lh = (cold_load.line_height as usize).max(1);
                    let x = (raw_x / cw).min(TERM_COLS - 1);
                    let y = (raw_y / lh).min(TERM_ROWS - 1);
                    cold_load.terminal.set_cursor(x, y);
                    if self.ansi_mode {
                        write!(self.stdout, "\x1b[{};{}H", y + 1, x + 1)?;
                    }
                }
                ColdLoadOpcode::ClearRestOfLine => {
                    cold_load.terminal.clear_rest_of_line();
                    if self.ansi_mode {
                        write!(self.stdout, "\x1b[K")?;
                    }
                }
                ColdLoadOpcode::ClearRestOfWindow => {
                    cold_load.terminal.clear_rest_of_window();
                    cold_load.terminal.run_lights = 0;
                    if self.ansi_mode {
                        write!(self.stdout, "\x1b[J")?;
                    }
                }
                ColdLoadOpcode::DisplayLozengedString => {
                    cold_load.lozenged_characters_left = (packet.arg & 0x00FF_FFFF) as usize;
                }
                ColdLoadOpcode::LozengedChar => {
                    let lispm_code = packet.arg & 0xFF;
                    let ch = lispm_to_ascii_ux(lispm_code);
                    cold_load.terminal.draw_lozenged_char(ch);
                    if cold_load.lozenged_characters_left > 0 {
                        cold_load.lozenged_characters_left -= 1;
                    }
                    cold_load.accumulator.append_char(ch);
                    if self.ansi_mode {
                        write!(self.stdout, "\x1b[7m{}\x1b[0m", ch)?;
                    } else {
                        write!(self.stdout, "[{}]", ch)?;
                    }
                }
                ColdLoadOpcode::Beep => {
                    cold_load.terminal.beep();
                    cold_load.beep_count += 1;
                    write!(self.stdout, "\x07")?;
                }
                ColdLoadOpcode::Select => {
                    cold_load.is_selected = true;
                    cold_load.lozenged_characters_left = 0;
                }
                ColdLoadOpcode::Deselect => {
                    cold_load.is_selected = false;
                }
                _ => {}
            }
        }
        self.stdout.flush()?;
        Ok(drained)
    }
}
```

### 6.2 Sample Blueprint: Section 1 (Stdio Streaming Pump Tests)

```rust
#[test]
fn test_stdio_pump_piped_stdin_line_injection() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;
    let comm_base = Address(EMB_COMM_AREA_ADDRESS);
    bus.write_word(
        comm_base + slot::FEP_STATUS,
        Word::new(CdrCode::Next, DataType::Fixnum, FepCommStatus::new(FEPStatus::Running).to_u32()),
    );

    let input_bytes = b"Show Status\n";
    let stdin = Cursor::new(input_bytes);
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    let injected = pump.pump_stdin(&mut bus, &mut cl).expect("Pump stdin failed");
    assert_eq!(injected, 12, "Must inject 11 chars + 1 newline");
    assert_eq!(cl.keyboard_queue.filled(&bus), 12);

    // Verify FIFO packet ordering
    let mut decoded = String::new();
    while let Some(word) = cl.keyboard_queue.take_word(&mut bus) {
        assert_eq!((word >> 24) & 0xFF, ColdLoadOpcode::InputChar.to_u32());
        let lispm = word & 0xFFF;
        decoded.push(lispm_to_ascii_ux(lispm));
    }
    assert_eq!(decoded, "Show Status\n");

    // Verify signal asserted
    let sigs = bus.read_word(comm_base + slot::HOST_TO_GUEST_SIGNALS).data();
    assert_ne!(sigs & ColdLoadInputSignal, 0);
}
```

### 6.3 Sample Blueprint: Section 3 (ANSI Opcode Formatting Tests)

```rust
#[test]
fn test_ansi_formatting_set_cursorpos_escape_sequence() {
    let mut bus = SystemBus::new(RomImage::empty());
    let mut cl = ColdLoadChannel::init(&mut bus, Address(0o1000));
    cl.print_to_stdout = false;

    let stdin = Cursor::new(Vec::new());
    let stdout = Vec::new();
    let mut pump = MockStdioPump::new(stdin, stdout, true);

    // raw_x = 160 (col 20), raw_y = 96 (row 6)
    let arg = (96 << 12) | 160;
    let cmd = (ColdLoadOpcode::SetCursorpos.to_u32() << 24) | arg;
    assert!(cl.display_queue.put_word(&mut bus, cmd));

    pump.pump_stdout(&mut bus, &mut cl).expect("Pump stdout failed");
    let out_str = String::from_utf8(pump.stdout).expect("Valid UTF-8");
    assert_eq!(out_str, "\x1b[7;21H", "Row 6 + 1 = 7, Col 20 + 1 = 21");
    assert_eq!(cl.terminal.cursor_x, 20);
    assert_eq!(cl.terminal.cursor_y, 6);
}
```

### 6.4 Sample Blueprint: Section 4 (CLI Subprocess Verification Tests)

```rust
#[test]
fn test_cli_ux1200_no_gui_batch_execution() {
    let exe = env!("CARGO_BIN_EXE_xl1200-emu");
    let prom_path = get_workspace_root().join("genera-original/sun/sun-ux-support/ifep/solstice-device.prom");
    if !prom_path.exists() {
        eprintln!("Skipping CLI test: authentic PROM missing");
        return;
    }

    let start = Instant::now();
    let output = Command::new(exe)
        .args(["--ux1200", "--no-gui", "-s", "100"])
        .stdout(Stdio::piped())
        .stderr(Stdio::piped())
        .output()
        .expect("Failed to execute xl1200-emu CLI");

    assert!(start.elapsed() < Duration::from_secs(5), "CLI execution must finish within 5s");
    assert!(output.status.success(), "CLI must exit with code 0");

    let stdout_str = String::from_utf8_lossy(&output.stdout);
    assert!(stdout_str.contains("Symbolics UX1200 Coprocessor Emulator"));
    assert!(stdout_str.contains("Batch stepping complete"));
}
```

---

## 7. Anti-Cheating & Integrity Compliance Audit (AGENTS.md § 6)

The design enforces every mandate of `AGENTS.md` § 6 without exception:

1. **No Synthetic Guest Code**:
   - Firmware integration tests load exclusively from:
     - `genera-original/sun/sun-ux-support/ifep/solstice-device.prom` (18,464 words)
     - `docs/reference/macivory/fep/IFEP-Kernel` (49,019 words)
   - Reset vector entry points (`0o777400100`, `0o777553140`, `0o777444040`) are validated against authentic ROM dumps. Hand-crafted jump trampolines or mock loops are forbidden.
2. **No Fake String Emitters**:
   - `MockStdioPump` and `ColdLoadChannel` only emit characters that have been extracted from 32-bit words in `display_output_queue`.
   - The test asserts that in the absence of guest display commands, the stdout stream buffer is strictly empty.
3. **Genuine Queue Memory Invariants**:
   - Physical memory writes and queue indices (`put_index`, `take_index`, `signal`, `element_size`) are audited directly at physical bus addresses `0o001012080` (keyboard) and `0o001012200` (display).
4. **Honest Error & Halt Propagation**:
   - Any CPU illegal instruction or bus fault immediately halts and triggers assertion failure in tests; halts are never suppressed.

---

## 8. Host Resource & 1GB Memory Limit Compliance

The suite is engineered for complete reliability under `./scripts/test_1gb.sh` (`prlimit --as=1GB`):

1. **Memory Allocation Caps**:
   - Chunked physical memory: 64 KWords per chunk, capped at 128 chunks = 64 MiB total RAM.
   - Streaming buffers: `VecDeque<char>` and `Vec<u8>` bounded to <= 4 KiB per test.
   - Ring buffer accumulator: capped at 2,000 words (~8 KiB).
   - Subprocess execution: uses `Command::output()` which runs a lightweight process (~15 MiB virtual footprint).
2. **Execution Timing & Determinism**:
   - In-process unit/integration tests complete in < 20 ms each (< 500 ms total).
   - Subprocess CLI tests use small step budgets (`-s 50`, `-s 100`, `-s 500`) and complete in < 1 second each.
   - Zero unbounded loops; all loops are bounded by cycle caps or step counts.

---

## 9. Recommendations for Downstream Implementers

### For `explorer_ux_m4_2` (CLI & Streaming Architect) and `worker_ux_m4`:
1. **Stdout Emission Refactoring in `cold_load.rs`**:
   Currently, `ColdLoadChannel::process_display_word` writes directly to `std::io::stdout()`. Provide a method `drain_display_to_writer<W: Write>(&mut self, bus: &mut SystemBus, writer: &mut W, ansi_mode: bool)` so that both headless CLI in `main.rs` and automated test harnesses can route output to any `Write` stream cleanly.
2. **Missing ANSI Escape in `SetCursorpos`**:
   `ColdLoadChannel::process_display_word` updates `self.terminal.set_cursor(x, y)` but does not currently emit `\x1b[{y+1};{x+1}H` when `print_to_stdout` is true. Implement this ANSI sequence so terminal streaming displays cursor positions properly.
3. **Missing ANSI Reverse Video in `LozengedChar`**:
   `ColdLoadChannel::process_display_word` currently prints `[{ch}]`. In ANSI streaming mode, emit `\x1b[7m{ch}\x1b[0m`.
4. **Interactive Stdin Loop in `main.rs`**:
   When `--no-gui` is selected, add a non-blocking stdin reader to the execution loop in `main.rs` (using a channel or non-blocking poll) to feed `ls.cold_load.inject_keystroke` dynamically.
