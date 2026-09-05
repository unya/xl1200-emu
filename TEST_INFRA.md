# Test Infrastructure & E2E Verification Guide

This document defines the automated test infrastructure, execution conventions, authoritative oracle derivations, and systematic test coverage tiers for the Symbolics Ivory CPU emulator (`xl1200-emu`) and its coprocessor life-support subsystems.

---

## 1. Test Infrastructure Architecture

The workspace testing framework is integrated within Cargo and Nix devshell tooling, utilizing Rust's native integration testing harness alongside unit tests co-located in crates:

```text
ivory/
├── crates/
│   ├── ivory-core/           # Tagged words (40-bit), architecture definitions
│   ├── ivory-disasm/         # Disassembler instruction decoding tests
│   ├── ivory-rom/            # Boot ROM image parsing and 5-byte unpacking tests
│   ├── ivory-tape/           # Genera tape stream reader & decompression tests
│   └── xl1200-emu/           # Ivory CPU & life-support emulator
│       ├── src/              # Subsystem implementation & co-located unit tests (32 tests)
│       └── tests/            # Opaque-box integration & E2E test suites
│           └── e2e_fep_tests.rs # 4-Tier comprehensive E2E test suite (16 tests)
├── TEST_INFRA.md             # This document: architecture & test execution guide
└── TEST_READY.md             # Test readiness report, checklist, and pass/fail audit
```

### Module Boundary Isolation
Integration tests under `crates/xl1200-emu/tests/` exercise the emulator strictly through its public crate interfaces:
- `xl1200_emu::IvoryCpu` and `xl1200_emu::SystemBus` for CPU pipeline stepping and instruction execution.
- `xl1200_emu::Debugger` for cycle-stepped tracing, breakpoints, and life-support coordinated polling.
- `xl1200_emu::life_support::cold_load::ColdLoadChannel` and `xl1200_emu::life_support::queue::EmbQueue` for virtual device circular buffers and command decoding.
- `xl1200_emu::gui::terminal::{TerminalState, Cell, TERM_COLS, TERM_ROWS}` for 80x24 character grid rendering and screen inspection.
- `xl1200_emu::life_support::{LifeSupportManager, HostPersonality}` and `xl1200_emu::macivory::*` for coprocessor memory mapping, shared communication area (`embCommunicationArea`), and FEP reset handshakes.

---

## 2. Test Execution Commands

All test and build invocations must run within the Nix development environment (`nix develop`):

### Workspace-Wide Test Suite
Run all unit tests, doc tests, and integration test suites across all 5 workspace crates:
```bash
nix develop --command cargo test
```

### E2E Integration Test Suite Only
Execute exclusively the opaque-box end-to-end integration test suite:
```bash
nix develop --command cargo test --test e2e_fep_tests
```

### Targeted Tier Execution
Filter test execution by systematic tier prefix:
```bash
# Tier 1: Feature Coverage tests
nix develop --command cargo test --test e2e_fep_tests test_tier1

# Tier 2: Boundary & Corner Cases
nix develop --command cargo test --test e2e_fep_tests test_tier2

# Tier 3: Cross-Feature Combinations
nix develop --command cargo test --test e2e_fep_tests test_tier3

# Tier 4: Real-World Scenarios
nix develop --command cargo test --test e2e_fep_tests test_tier4
```

### Emulation CLI Verification
Verify live batch execution with coprocessor mode and automated command injection:
```bash
# Headless stepping with trace output (500 cycles)
nix develop --command cargo run --bin xl1200-emu -- --macivory -s 500 -t --no-gui

# Stepping with automated command delivery
nix develop --command cargo run --bin xl1200-emu -- --macivory --send-command "Show Status" -s 1000 -t --no-gui
```

---

## 3. Systematic 4-Tier Test Framework

The E2E test harness (`crates/xl1200-emu/tests/e2e_fep_tests.rs`) implements a 4-tier opaque-box test strategy covering all requirements specified in `PROJECT.md` and `ORIGINAL_REQUEST.md`:

```text
+-------------------------------------------------------------------------+
|                  Tier 4: Real-World Scenarios                           |
|  - MacIvory memory mapping (Device-PROM + IFEP-Kernel)                  |
|  - 100-cycle boot stepping past reset vector                            |
|  - End-to-end prompt detection + "Show Status\r" command ingestion      |
+-------------------------------------------------------------------------+
|                  Tier 3: Cross-Feature Combinations                     |
|  - CPU instruction stepping coupled with ColdLoadChannel polling        |
|  - FEPReset handshake transitioning GuestStatus + key delivery          |
|  - Terminal state synchronization across full boot session transcript   |
+-------------------------------------------------------------------------+
|                  Tier 2: Boundary & Corner Cases                        |
|  - Empty command injection ("" -> '\r' code 0o215)                      |
|  - 80-column line filling and automatic line-wrapping                   |
|  - 24-row bottom boundary scrolling and content preservation            |
|  - Coordinate clamping (1000, 500 -> 79, 23) and window clear bounds    |
|  - EmbQueue ring-buffer overflow rejection and circular wrap-around     |
|  - Adversarial character encodings (Backspace, Tab stops, Rubout, Abort)|
+-------------------------------------------------------------------------+
|                  Tier 1: Feature Coverage                               |
|  - CPU execution past reset vector with literal & arithmetic ops        |
|  - ColdLoadChannel opcode decoding (DrawChar, Clear, Lozenged, Beep)    |
|  - TerminalState prompt detection (screen_has_prompt("FEP> "))          |
|  - Keyboard queue ingestion, LispM encoding, and signal assertion       |
+-------------------------------------------------------------------------+
```

### Tier 1: Feature Coverage
1. `test_tier1_cpu_reset_vector_execution`:
   - Validates CPU reset vector inspection at `Address::RESET_PC` (`0o777400100`).
   - Verifies instruction fetch and execution past reset address.
   - Validates stack pointer progression, TOS value, cycle counting, and sequential PC advancement.
   - Cross-checks against real `Device-PROM` dump (`docs/reference/macivory/fep/Device-PROM`) if present.
2. `test_tier1_cold_load_channel_drawing_opcodes`:
   - Validates opcode dispatch on `display_output_queue`: `DrawChar`, `ClearRestOfLine`, `ClearRestOfWindow`, `LozengedChar`, and `Beep`.
   - Confirms character placement and lozenged attribute updates in terminal cells.
3. `test_tier1_prompt_detection_logic`:
   - Tests `screen_has_prompt` oracle on empty screens, partial prompt fragments (`"FEP"`), and complete prompts (`"FEP> "`).
   - Verifies prompt detection on both line 0 and subsequent lines following multi-line banner output.
   - Tests `screen_text` line-trimming and multi-row extraction.
4. `test_tier1_keyboard_queue_ingestion`:
   - Validates `send_char` character delivery into `keyboard_input_queue`.
   - Confirms `ColdLoadOpcode::InputChar` (`0o0200 << 24`) tag packing and LispM character code payload.
   - Verifies assertion of host-to-guest interrupt signal (bit 0) in `embCommunicationArea`.
   - Confirms drainage of `pending_keys` during life-support polling.

### Tier 2: Boundary & Corner Cases
5. `test_tier2_empty_command_handling`:
   - Injects empty command `""` via `send_command`.
   - Verifies that only carriage return (`\r` -> LispM `0o215`) is sent, avoiding buffer corruption.
   - Verifies empty queue reads return `None` without underflow or fault.
6. `test_tier2_max_line_length_and_terminal_wrapping`:
   - Emits exactly 80 characters without newlines on row 0.
   - Validates automatic wrap to row 1, column 0, and preserves row 0 character integrity.
7. `test_tier2_terminal_scrolling_at_bottom_boundary`:
   - Emits characters at row 23 (`TERM_ROWS - 1`) followed by `\n`.
   - Verifies terminal scroll-up: row 23 shifts to row 22, row 23 clears to spaces, and cursor Y remains clamped at 23.
8. `test_tier2_coordinate_boundary_clamping`:
   - Tests cursor positioning beyond screen bounds (`(1000, 500)` clamped to `(79, 23)`).
   - Validates `clear_rest_of_line` at rightmost column 79 and leftmost column 0.
   - Validates `clear_rest_of_window` resetting the entire screen.
9. `test_tier2_queue_overflow_and_circular_wraparound`:
   - Tests `EmbQueue` circular buffer boundary: filling to maximum capacity (`size - 1 = 7`), rejecting the 8th write, draining 3 items, writing 3 items across the ring buffer boundary, and verifying exact FIFO recovery.
10. `test_tier2_adversarial_character_encodings`:
    - Validates Symbolics ASCII-to-LispM character translations for control characters: `\r` (`0o215`), `\n` (`0o212`), `\t` (`0o211`), `\x08` (`0o210`), `\x7f` (`0o177`), `\x1b` (`0o237`).
    - Validates backspace behavior (cursor retreating without underflowing column 0).
    - Validates tab stop progression (8-column intervals) and non-ASCII fallback handling.

### Tier 3: Cross-Feature Combinations
11. `test_tier3_cpu_stepping_with_cold_load_polling`:
    - Tests execution of CPU instruction stepping through `Debugger` while virtual device channels are polled.
    - Confirms that guest display output is drained and rendered during stepping.
12. `test_tier3_life_support_fep_reset_handshake_and_key_delivery`:
    - Verifies embedded handshake protocol: guest sets `RESET_REQUEST` to `ResetRequest::FEPReset` (`-1`).
    - Verifies host acknowledges request by clearing `RESET_REQUEST` to `0` (`NoReset`) and sets `GUEST_STATUS` to `GuestStatus::Running` (`5`).
    - Verifies keystroke transmission through life-support interface following handshake.
13. `test_tier3_terminal_state_synchronization_and_formatting`:
    - Simulates full multi-stage FEP startup transcript (banner, bus initialization note, ready status, prompt).
    - Verifies screen formatting, line breaks, cursor coordinates, and prompt detection.

### Tier 4: Real-World Scenarios
14. `test_tier4_macivory_coprocessor_memory_mapping`:
    - Initializes full MacIvory coprocessor memory environment.
    - Validates BootROM communications area at `0o777400000` (`EMB_COMM_AREA_ADDRESS`, `SYSTEM_TYPE_MACIVORY3`).
    - Validates `embCommunicationArea` at `0o001011000` (magic `0x454D4244`, version 1, system type 524).
    - Validates circular channel linked list: ColdLoad (type 6) -> Console -> Disk -> HostFile -> Network -> SCSI -> Command -> NULL.
    - Validates `IFEP-Kernel` mapping in RAM above Boot ROM.
15. `test_tier4_e2e_stepping_past_reset_vector`:
    - Boots from `Device-PROM` image into MacIvory life-support.
    - Executes 100 cycles via `Debugger`.
    - Confirms CPU steps past reset entry point without illegal opcode aborts or frame corruption.
16. `test_tier4_e2e_fep_prompt_and_send_command_workflow`:
    - Simulates guest FEP prompt emission (`FEP> `).
    - Synchronizes command injection with prompt detection.
    - Delivers `Show Status` command followed by carriage return.
    - Simulates guest reading command word-by-word from `keyboard_input_queue`.
    - Confirms 12-character command sequence (`"Show Status\r"`) is consumed with FIFO fidelity and queue is emptied.

---

## 4. Authoritative Output Derivation & Oracles

Every test expectation in this suite is derived from authoritative ground-truth specifications:

1. **Life-Support Protocol & Slot Offsets**:
   - `docs/reference/macivory/substrate/embed.h`: Defines `embCommunicationArea` layout, slot constants (slots 0–46), `ResetRequest` enum (-6 to +1), `GuestStatus` enum (-2 to +5), and channel headers.
   - `docs/reference/macivory/substrate/reset.c`: Defines FEP reset request processing and communication area re-initialization.
2. **Cold Load Console & Character Encodings**:
   - `docs/reference/macivory/substrate/Cold-Load.c` & `docs/reference/macivory/substrate/ASCII-LispM-Code-Conversions.c`:
     Defines opcode values (`DrawChar = 0`, `SetCursorpos = 1`, `ClearRestOfLine = 2`, `ClearRestOfWindow = 3`, `InputChar = 0o200`), 80x24 grid geometry, and LispM control character codes (`0o215` Return, `0o210` Backspace, etc.).
   - `og2/combined-release/sys.sct/sys/cold-load-stream.lisp`: OpenGenera 2.0 reference for character stream formats.
3. **Ivory CPU Architecture**:
   - `docs/DEVELOPER_GUIDE.md`: 40-bit tagged word architecture, CDR codes, data types, 5-byte EPROM packing, reset vector `0o777400100`.
   - `og2/combined-release/sys.sct/i-sys/opdef.lisp`: Macroinstruction opcodes, function call stack frames (`Continuation` + `Control Register`).

---

## 5. Adversarial Verification & Anti-Cheat Invariants

To guarantee genuine implementation and prevent facade test implementations:
- **State Mutation Verification**: Every test modifies bus memory or terminal grid state and verifies observable mutations rather than returning hardcoded constants.
- **Dynamic FIFO Drain**: Queue tests verify both `filled` count and exact item-by-item dequeue order, checking that dequeues from exhausted queues safely return `None`.
- **Circular Buffer Wrap**: Tests exercise queue operations where head and tail pointers wrap around ring buffer bounds.
- **Strict Coordinate Clamping**: Coordinates exceeding grid limits (`1000, 500`) are asserted to clamp strictly to `(TERM_COLS - 1, TERM_ROWS - 1)`.
