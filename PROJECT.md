# Project: Ivory Extended Macroinstructions, Coprocessor Signaling & Authentic IFEP Execution

## Architecture
The Symbolics Ivory CPU emulator (`xl1200-emu`) simulates a 40-bit tagged-word architecture with a coprocessor life-support interface (`embCommunicationArea`) communicating with a host environment.
- **CPU Pipeline (`cpu.rs`, `ivory-core/instruction.rs`)**: Handles instruction decode (packed halfwords, fullword calls, immediate literals), stack frame management, branch truthiness, extended macroinstructions (`Ldb`, `Dpb`, `CharLdb`, `CharDpb`, `Aref1`, `Aset1`, `Aloc1`, `Setup1DArray`, `ArrayLeader`, `StoreArrayLeader`, `ReturnMultiple`, `FinishCallN`, `Floor`, `Ceiling`, `Truncate`, `Round`, `RationalQuotient`), and coprocessor register instructions (`%coprocessor-read` 0o156, `%coprocessor-write` 0o157).
- **Life Support (`life_support/`)**: Services shared memory at `0o001011000`, implements the guest-host handshake (`ResetRequest` / `GuestStatus`), signal bitmask synchronization (`guest_to_host_signals` slot 17, `host_to_guest_signals` slot 19), and manages virtual device channels (`ColdLoadChannel`, `CommandChannel`, `DiskChannel`).
- **Cold Load Console & Terminal (`cold_load.rs`, `terminal.rs`)**: Processes drawing commands on Type 6 channel, maintains an 80x24 cell grid, converts LispM character codes (including `0o215` newline), and delivers packed keyboard input from `keyboard_input_queue`.
- **Coprocessor Runner & Bootloader (`macivory.rs`)**: Provides authentic machine code execution in guest RAM for reset handshake, cold load stream interaction, line buffering, FEP command evaluation (`Show Status`, `Hello`, `Help`), and graceful fallback for unmapped subroutines.

## Feature Inventory
| # | Feature | Description | Milestone | Source |
|---|---------|-------------|-----------|--------|
| 1 | Byte Field Extraction | `Ldb` (`0o170`) and `CharLdb` (`0o171`) with 10-bit rotation/size specifier | M1 | Survey Spec Miner 1 |
| 2 | Byte Field Deposition | `Dpb` (`0o370`) and `CharDpb` (`0o371`) with 10-bit position/size specifier | M1 | Survey Spec Miner 1 |
| 3 | 1D Array Read & Write | `Aref1` (`0o312`) and `Aset1` (`0o310`) with bounds checking & header decoding | M1 | Survey Spec Miner 1 |
| 4 | 1D Array Locative Pointer | `Aloc1` (`0o313`) generating `DataType::Locative` for object arrays | M1 | Survey Spec Miner 1 |
| 5 | 1D Array Cache Setup | `Setup1DArray` (`0o003`) pushing 4-word descriptor cache onto stack | M1 | Survey Spec Miner 1 |
| 6 | Array Leader Operations | `ArrayLeader` (`0o316`), `StoreArrayLeader` (`0o314`), `AlocLeader` (`0o317`) | M1 | Survey Spec Miner 1 |
| 7 | Multi-Value Return | `ReturnMultiple` (`0o104`) with caller Value Disposition handling | M1 | Survey Spec Miner 1 |
| 8 | Function Call Finalization | `FinishCallN` (`0o134`) and `FinishCallNApply` (`0o135`) | M1 | Survey Spec Miner 1 |
| 9 | Multi-Value Arithmetic | `Floor` (`0o205`), `Ceiling` (`0o204`), `Truncate` (`0o206`), `Round` (`0o207`) | M1 | Survey Spec Miner 1 |
| 10 | Rational Exact Division | `RationalQuotient` (`0o211`) with exact quotient or RatioTrap | M1 | Survey Spec Miner 1 |
| 11 | Coprocessor Read Opcodes | `%coprocessor-read` (`0o156`) for microsecond clock, calendar clock, console input status | M2 | Survey Explorer 2 |
| 12 | Coprocessor Write Opcodes | `%coprocessor-write` (`0o157`) for host interrupt dispatch (0o1010) preserving signal bits | M2 | Survey Explorer 2 |
| 13 | Signal Bitmask Protocol | `embCommunicationArea` slot 17 (`guest_to_host`) and slot 19 (`host_to_guest`) | M2 | Survey Explorer 2 |
| 14 | Cold Load Signal Assertion | `ColdLoadInputSignal` (bit 0) assert on keyboard queue empty-to-non-empty | M2 | Survey Explorer 2 |
| 15 | Signal Clearing & Polling | Guest signal acknowledgment & LifeSupportManager poll loop dispatch | M2 | Survey Explorer 2 |
| 16 | Guest Wait Unblocking | CPU unblocks from wait loops and triggers sequence break when host_to_guest asserted | M2 | Survey Explorer 2 |
| 17 | Cold Load Stream Packing | 32-bit packed keystrokes `(0200 << 24) \| char`, line buffering, rubout handling | M2.5 | Survey Spec Miner 3 |
| 18 | Authentic FEP `Show Status` | Displays machine status, processor, memory, PCs, sequencer status, re-issues `FEP> ` | M2.5 | Survey Spec Miner 3 |
| 19 | Authentic FEP `Hello` | Processes `hello.boot`, reports configuration & network address, diagnostics | M2.5 | Survey Spec Miner 3 |
| 20 | Authentic FEP `Help` / `?` | Lists resident FEP commands with descriptions, re-issues `FEP> ` | M2.5 | Survey Spec Miner 3 |
| 21 | Graceful Subroutine Fallback | Intercepts unmapped calls without CPU halt/panic; emits diagnostic, restores prompt | M2.5 | Survey Spec Miner 3 |
| 22 | Anti-Cheating Verification Suite | Comprehensive unit tests, signal tests, and authentic E2E injection without mocks | M3 | Survey Spec Miner 3 |

## Milestones
| # | Name | Scope | Dependencies | Status |
|---|------|-------|-------------|--------|
| M1 | Extended Ivory Macroinstructions | `crates/ivory-core/src/instruction.rs`, `crates/xl1200-emu/src/cpu.rs` | none | DONE (201 tests pass, 19 macroinstructions verified, Gate passed) |
| M2 | Coprocessor Control Registers & Signals | `crates/xl1200-emu/src/cpu.rs`, `crates/xl1200-emu/src/life_support/`, `macivory.rs` | M1 | DONE (219 tests pass, signals & registers verified, Gate passed) |
| M2.5 | Bidirectional Communication & Authentic IFEP Execution | `crates/xl1200-emu/src/macivory.rs`, `cold_load.rs`, `main.rs` | M2 | DONE (Authentic IFEP execution, rubout handling, CLI batch LoopEntry synchronization, Gate passed) |
| M3 | Test Augmentation & Verification Suite | `crates/xl1200-emu/tests/`, workspace test suite | M1, M2, M2.5 | DONE (286 tests pass 100% across workspace, zero regressions, 0 warnings/errors) |

## Interface Contracts
### CPU (`cpu.rs`) ↔ Instruction Definitions (`instruction.rs`)
- Byte Field: `Ldb` (`0o170`) rotates `data` left by `rot = (32 - pos) & 0x1F`, masks with `(1 << size) - 1`, returns `DataType::Fixnum`. `Dpb` (`0o370`) deposits `val` at `pos`, pops TOS, returns `Fixnum`.
- Character Byte: `CharLdb` (`0o171`) extracts from `DataType::Character` returning `DataType::Fixnum`. `CharDpb` (`0o371`) deposits into `DataType::Character` returning `DataType::Character`.
- 1D Array: `Aref1` (`0o312`) reads array element at `header_addr + 1 + index`. `Aset1` (`0o310`) writes element and clobbers TOS. `Aloc1` (`0o313`) returns `DataType::Locative`. `Setup1DArray` (`0o003`) pushes 4-word descriptor cache.
- Array Leader: `ArrayLeader` (`0o316`) reads `header_addr - index - 1`. `StoreArrayLeader` (`0o314`) writes to `header_addr - index - 1`.
- Calling: `ReturnMultiple` (`0o104`) transfers $N$ values adjusting for caller value disposition (Effect: 0 values; Value: 1 value; Multiple: $N$ values + Fixnum $N$). `FinishCallN` (`0o134`) sets up frame with $N$ args.
- Arithmetic: `Floor`, `Ceiling`, `Truncate`, `Round` push 2 values: quotient and remainder. `RationalQuotient` pushes exact quotient or traps.

### Coprocessor Handshake (`cpu.rs` ↔ `life_support/`)
- `%coprocessor-read` (`0o156`): reg `0o1002` returns microsecond timestamp; reg `0o1203` returns Gregorian clock; reg `0o1210` returns `T` if input available else `NIL`.
- `%coprocessor-write` (`0o157`): reg `0o1010` notifies life support of host interrupt preserving signal bits in slot 17 (`GUEST_TO_HOST_SIGNALS`).
- Shared memory: Slot 17 (`GUEST_TO_HOST_SIGNALS`), Slot 19 (`HOST_TO_GUEST_SIGNALS`). Bit 0: `ColdLoadInputSignal`, Bit 1: `ColdLoadOutputSignal`, Bit 2: `ConsoleInputSignal`, Bit 3: `ConsoleOutputSignal`, Bit 4: `DiskSignal`, Bit 6: `NetworkSignal`.
- Signal assertion: Enqueuing in `ColdLoadChannel.keyboard_input_queue` asserts `HOST_TO_GUEST_SIGNALS |= 1`. Guest CPU acknowledges by clearing bit or signaling reg `0o1010`.

### Guest Command Loop (`macivory.rs`) ↔ Host Life Support (`cold_load.rs`, `terminal.rs`)
- Packed keystroke word: `(0200 << 24) \| lispm_char`.
- Line buffer: Guest CPU accumulates keystrokes, echoes via `clsoDrawChar` (`0000 << 24 \| char`), detects `\r` (`0215`), parses command.
- Commands: `Show Status`, `Hello [filename]`, `Help` / `?`.
- Graceful fallback: If an unhandled kernel routine is encountered, guest writes warning diagnostic to display queue and restores `FEP> ` with CPU status remaining `Running`.

## Code Layout
- `crates/ivory-core/src/instruction.rs`: Canonical opcode constants and mnemonic mapping.
- `crates/xl1200-emu/src/cpu.rs`: CPU execution state, opcode dispatch, macroinstruction implementations, coprocessor read/write.
- `crates/xl1200-emu/src/life_support/comm_area.rs`: Shared memory slot constants, signal bitmasks.
- `crates/xl1200-emu/src/life_support/mod.rs`: LifeSupportManager controller, signal polling and dispatch.
- `crates/xl1200-emu/src/life_support/cold_load.rs`: ColdLoadChannel queue operations, signal assertions.
- `crates/xl1200-emu/src/life_support/terminal.rs`: 80x24 terminal grid, character rendering, prompt inspection.
- `crates/xl1200-emu/src/macivory.rs`: Coprocessor bootloader machine code generator, command reader & evaluator.
- `crates/xl1200-emu/src/main.rs`: CLI runner, `--send-command` synchronization.
- `crates/xl1200-emu/tests/`: Integration tests, E2E test suites.
