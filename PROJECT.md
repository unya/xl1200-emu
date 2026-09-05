# Project: Ivory Coprocessor FEP Execution & Console Interaction

## Architecture
The Symbolics Ivory CPU emulator (`xl1200-emu`) simulates a 40-bit tagged-word architecture with a coprocessor life-support interface (`embCommunicationArea`) communicating with a host environment.
- **CPU Pipeline (`cpu.rs`)**: Handles instruction decode (packed halfwords, fullword calls, immediate literals), stack frame management (2-word frames: Continuation + Control Register), branch truthiness, and macroinstructions (`LDB`, `DPB`, `CoprocessorRead/Write`).
- **Life Support (`life_support/`)**: Services shared memory at `0o001011000`, implements the guest-host handshake (`ResetRequest` / `GuestStatus`), and manages virtual device channels (`ColdLoadChannel`, `CommandChannel`, `DiskChannel`).
- **Cold Load Console & Terminal (`cold_load.rs`, `terminal.rs`)**: Processes drawing commands on Type 6 channel, maintains an 80x24 cell grid (640x384 pixels, 8x16 font), converts LispM character codes (including `0o215` newline), and delivers keyboard input from `keyboard_input_queue`.

## Feature Inventory
| # | Feature | Description | Milestone | Source |
|---|---------|-------------|-----------|--------|
| 1 | Fullword Call Sequential Advancing | `CallIndirect`, `CallCompiledEven`, `CallCompiledOdd` must advance sequentially in caller (`PC.address + 1`) to setup arguments; transfer only on `FinishCall`. | M1 | Survey Explorer 1 & 2 |
| 2 | Two-Word Frame Header & Return | Stack frames consist of `FP + 0` (Continuation) and `FP + 1` (Control Register); `ReturnSingle` dynamically computes caller FP and LP from Control Register bitfields. | M1 | Survey Explorer 1 |
| 3 | Strict NIL Truthiness | Only `DataType::Nil` (`0o24`) evaluates as false; `DataType::Null` (`0o00`) and uninitialized tags do not evaluate as false. | M1 | Survey Explorer 1 |
| 4 | Branch Pop Alignment | Align branch opcodes pop counts with the authentic `ibranchcond` microcode matrix. | M1 | Survey Explorer 1 |
| 5 | Shared Memory Slot Alignment | Align `embCommunicationArea` slot offsets with `embed.h` (slot 21: channel_table, slot 23: cold_load, slot 32: reset_request, slot 58: guest_status). | M2 | Survey Explorer 2 |
| 6 | FEP Reset Handshake & Queue Flush | On `ResetRequest::FEPReset`, acknowledge request, transition `guest_status` to `Running`, and flush/re-initialize device channel queues. | M2 | Survey Explorer 2 |
| 7 | Memory Mapping for PROM & Kernel | Map `Device-PROM` (17,120 words) at `0o777400000` and `IFEP-Kernel` (49,019 words) into RAM at `0o777441340`. | M2 | Survey Explorer 2 |
| 8 | Opcode Extraction & Coordinate Unpacking | Extract opcodes with `(word >> 24) & 0xFF`, extract coordinates as 12-bit X and 12-bit Y, convert to grid cells. | M3 | Survey Explorer 2 & 3 |
| 9 | Pixel Dimensions & Queue Offsets | Set `ColdLoadChannel` dimensions to 640x384 pixels (8x16 font); relocate `kbd_queue_addr` (+80) and `dsp_queue_addr` (+200) to prevent collision with `progress_note`. | M3 | Survey Explorer 2 & 3 |
| 10 | LispM-to-ASCII Translation | Map Symbolics character codes to ASCII (`0o215` newline/carriage return, backspace, ASCII pass-through) for terminal rendering. | M3 | Survey Explorer 3 |
| 11 | Prompt Detection & Keyboard Injection | Implement `TerminalState` screen inspection (`has_prompt("FEP> ")`) and synchronize `--send-command` keystroke delivery with prompt readiness. | M3 | Survey Explorer 3 |
| 12 | End-to-End Integration & Verification | Execute past reset vector into FEP kernel prompt `FEP> `, render banner and prompt, and verify `--send-command "Show Status"` is consumed. | M4 | ORIGINAL_REQUEST |

## Milestones
| # | Name | Scope | Dependencies | Status |
|---|------|-------|-------------|--------|
| M1 | CPU Pipeline & Function Dispatch | `crates/xl1200-emu/src/cpu.rs` | none | DONE (Passed Gate 2: 79 tests pass, nested calls verified, batch stepping exit 0) |
| M2 | Life-Support Handshake & Memory Mapping | `crates/xl1200-emu/src/life_support/`, `crates/xl1200-emu/src/macivory.rs` | M1 interface | DONE (Passed Gate 1: 113 tests pass, FEPReset handshake, queue flush, ROM/RAM mapping verified) |
| M3 | Cold Load Console & Keyboard Queue | `crates/xl1200-emu/src/life_support/cold_load.rs`, `terminal.rs`, CLI | M2 interface | DONE (Passed Gate 1: 133 tests pass, opcode extraction, coordinates, prompt detection, CLI sync verified) |
| M4 | Final Milestone: E2E Test Suite Pass & Adversarial Hardening | End-to-end execution, prompt verification, `--send-command` processing | M1, M2, M3, TEST_READY.md | DONE (165 tests pass, Tier 1-4 E2E suite pass, Tier 5 hardening complete) |
| M5 | Victory Remediation & Authentic FEP Boot | Reset vector resolution, authentic coprocessor bootloader, guest prompt rendering & command consumption, full de-mocking | M4 | DONE (Passed Gate 2: 186 tests pass, 0-leak SP, live prompt & `--send-command` exit 0, Forensic Audit CLEAN) |

## Interface Contracts
### CPU (`cpu.rs`) ↔ Memory Bus (`bus.rs`)
- Function: `cpu.step(&mut bus)` executes 1 instruction cycle.
- Call protocol: Fullword `StartCall` (`0o50..=0o57`) writes frame header (`ret_pc`, `control_register`) to stack at `FP`, sets `CONTINUATION` register to target entry point, advances `PC = current_pc.address + 1` in caller.
- Return protocol: `ReturnSingle` restores `SP = FP - 1`, `FP = FP - caller_frame_size`, `LP = FP + arg_size`, `PC = CONTINUATION`.
- Coprocessor registers: `CoprocessorRead` register `0o1002` returns microsecond timestamp; `CoprocessorWrite` register `0o1010` notifies life-support of guest interrupt.

### Life Support (`life_support/`) ↔ Cold Load Channel (`cold_load.rs`)
- Header layout:
  - Offset 0: `type` = 6 (`EmbColdLoadChannelType`)
  - Offset 2: `next` = link to next channel
  - Offset 3: `keyboard_input_queue` = `base + 80`
  - Offset 4: `display_output_queue` = `base + 200`
  - Offset 5: `display_width` = 640
  - Offset 6: `display_height` = 384
  - Offset 7: `character_width` = 8
  - Offset 8: `line_height` = 16
  - Offsets 9..=76: `progress_note`
- Drawing protocol:
  - Command word: `(opcode << 24) | arg`
  - Opcode 0 (`DrawChar`): `arg` contains character code; translated via `lispm_to_ascii_char` before grid insertion.
  - Opcode 1 (`SetCursorpos`): `raw_x = arg & 0xFFF`, `raw_y = (arg >> 12) & 0xFFF`. Grid position: `x = raw_x / 8`, `y = raw_y / 16`.
  - Opcode 2 (`ClearRestOfLine`): clear from cursor X to end of line.
  - Opcode 3 (`ClearRestOfWindow`): clear from cursor to bottom of window.

### Terminal Grid (`terminal.rs`) ↔ Emulator CLI (`main.rs`)
- `terminal.has_prompt(prompt: &str) -> bool`: returns true if `prompt` appears in active terminal lines.
- `terminal.screen_text() -> String`: returns current 80x24 buffer as formatted text.
- `--send-command`: waits until `terminal.has_prompt("FEP> ")` (or timeout), then enqueues characters into `keyboard_input_queue`, ensuring reliable command intake.

## Code Layout
- `crates/xl1200-emu/src/cpu.rs`: CPU state machine, instruction decode, call/return, branch evaluation, macroinstructions.
- `crates/xl1200-emu/src/life_support/comm_area.rs`: `embCommunicationArea` shared memory structure and slot constants.
- `crates/xl1200-emu/src/life_support/mod.rs`: Life-support controller, FEP reset handler, channel polling loop.
- `crates/xl1200-emu/src/life_support/cold_load.rs`: `ColdLoadChannel` implementation, opcode processing, coordinate mapping.
- `crates/xl1200-emu/src/life_support/terminal.rs`: 80x24 terminal grid, character rendering, prompt detection helpers.
- `crates/xl1200-emu/src/macivory.rs`: MacIvory coprocessor setup, ROM/RAM image loading, life-support wiring.
- `crates/xl1200-emu/src/main.rs`: CLI argument parsing (`--macivory`, `-s`, `-t`, `--no-gui`, `--send-command`), execution loop.
- `crates/xl1200-emu/tests/`: Integration tests, E2E test suite harnesses.
