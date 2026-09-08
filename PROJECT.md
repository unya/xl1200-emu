# Project: Symbolics UX1200 Coprocessor Boot and FEP Interaction

## Architecture
- Host Personality: `HostPersonality::UX1200` (`SystemTypeUX1200S = 0o1012`) operating in coprocessor mode.
- Firmware Layer:
  - `solstice-device.prom` (18,464 words, IFEP promE) mapped into Boot ROM space (`0o777400000` .. `0o777444037`).
  - `IFEP-Kernel` (49,019 words) mapped dynamically in RAM above the device PROM boundary (`0o777444040` .. `0o777603632`).
  - Reset vector at `0o777400100` (`0x00f88e40`) jumps directly into Solstice kernel entry point at word 17,952 of `IFEP-Kernel` (`0o777507100`) without bus byte-swapping.
- Life Support & Shared Memory (`EMB-COMMUNICATION-AREA` at `0o001011000`):
  - Magic identifier: `'DBME'` (`0x44424D45` / `"EMBD"` on Ivory).
  - Version: `1`, Number of slots: `45`.
  - Reset Request & Progression: `device_prom_reset_request_count` incremented on `BootReset` and `DevicePROMReset`.
  - Status word: `fep_status` (`RunningFEPStatus = 0`, `HaltedFEPStatus = 255`), `fep_busy` (bit 21), `fep_error` (bit 22).
- Cold Load Channel (Type 6 at `0o001012000`):
  - Display output queue (50 words): `clsoDrawChar` (0000L), `clsoSetCursorpos` (0001L), `clsoClearRestOfLine` (0002L), `clsoClearRestOfWindow` (0003L), `clsoLozengedChar` (0005L), `clsoBeep` (0012L).
  - Keyboard input queue (100 words): `clsoInputChar` (0200L), `ASCIItoLispM` translation (`\n` -> `SK_Return` 0215, `\r` -> `SK_Line` 0212, DEL -> `SK_Rubout` 0207).
  - Flow control: gated on `fep_status == RunningFEPStatus && !fep_busy && !fep_error`.
- Testing & Interaction Infrastructure:
  - Diagnostic Probing (`test-ivory` / `test.c`): Comm area validation, reset count progression, status transition monitoring.
  - Autoboot Scripting (`autoboot.c` / `cold_x.c`): Command injection, output queue decoding, prompt detection, automated FEP commands (`Show Status`, `Help`, `Hello`).
  - Interactive Terminal Streaming: Stdio / PTY connection to guest queues in `--ux1200 --no-gui`.

## Feature Inventory
| # | Feature | Description | Milestone | Source |
|---|---------|-------------|-----------|--------|
| 1 | UX1200 Host Personality | SystemTypeUX1200S (`0o1012`), VMEbus life-support structures | M1 | ORIGINAL_REQUEST R1 |
| 2 | Solstice Device PROM Loading | Parse and load 18,464-word `solstice-device.prom` into `0o777400000` | M1 | ORIGINAL_REQUEST R1 |
| 3 | Dynamic Kernel RAM Mapping | Map `IFEP-Kernel` at `BOOT_ROM_START + rom.word_count()` (`0o777444040`) | M1 | survey_ux_prom_loader |
| 4 | Canonical Reset Vector Execution | Execute from `0o777400100` (`0x00f88e40`) into Solstice entry (word 17,952) without bus byte-swapping | M1 | survey_ux_prom_loader |
| 5 | Comm Area Reset Request Count | Expose and increment `device_prom_reset_request_count` in `EmbCommArea` on `BootReset`/`DevicePROMReset` | M1 | survey_ux_spec_miner |
| 6 | CLI UX1200 Default ROM | Set `--ux1200` default ROM to `solstice-device.prom` in `main.rs` | M1 | survey_ux_emu_life_support |
| 7 | Communication Area Integrity Validation | Test harness validates `'EMBD'` identifier, version 1, and system type `0o1012` | M2 | ORIGINAL_REQUEST R2 |
| 8 | Device PROM Reset Count Probing | Test harness monitors `device_prom_reset_request_count` transitions during cold boot | M2 | ORIGINAL_REQUEST R2 |
| 9 | FEP Status & Busy/Error Transitions | Test harness detects `HaltedFEPStatus` -> `RunningFEPStatus` and checks `!fep_busy && !fep_error` | M2 | ORIGINAL_REQUEST R2 |
| 10 | Display Output Queue Packet Decoding | Decode `clsoDrawChar`, `clsoSetCursorpos`, `clsoClearRestOfLine`, `clsoClearRestOfWindow`, `clsoLozengedChar` | M3 | ORIGINAL_REQUEST R3 |
| 11 | Keyboard Input Queue Injection | Inject `clsoInputChar` packets with `ASCIItoLispM` character translation | M3 | ORIGINAL_REQUEST R3 |
| 12 | Autoboot Command Execution Runner | Automated runner for resident FEP commands (`Show Status`, `Help`, `Hello`) and prompt detection | M3 | ORIGINAL_REQUEST R3 |
| 13 | Interactive Terminal Streaming Mode | Live stdio/PTY streaming between host terminal and Cold Load queues in `--ux1200 --no-gui` | M4 | ORIGINAL_REQUEST R4 |
| 14 | Anti-Cheating & Integrity Verification | Ensure zero synthetic instructions, no fake strings, genuine CPU cycle progression | M1-M4 | ORIGINAL_REQUEST R5 |

## Milestones
| # | Name | Scope | Dependencies | Status |
|---|------|-------|-------------|--------|
| M1 | Authentic UX1200 Firmware Loading & Life Support | HostPersonality::UX1200, solstice-device.prom loading, dynamic kernel mapping, reset count, CLI default | none | DONE |
| M2 | FEP Diagnostic & Status Probing Harness | Phase 1 priority: test.c / test-ivory model diagnostic test suite | M1 | DONE |
| M3 | Autoboot Cold Load Command Execution | Phase 2 priority: autoboot.c & cold_x.c model command injection and output decoding | M2 | DONE |
| M4 | Interactive Terminal Streaming & E2E Acceptance | Phase 3 priority: CLI interactive mode, full regression suite, acceptance criteria | M3 | DONE |

## Interface Contracts
### `crates/xl1200-emu/src/life_support/mod.rs` ↔ `cpu.rs` & `bus.rs`
- `LifeSupportManager::init(bus, personality, rom_path, kernel_path)`:
  - Dynamically computes `rom_base = bus.rom.word_count()` (18,464 words for UX1200, 17,120 words for MacIvory).
  - Maps `IFEP-Kernel` at `Address::BOOT_ROM_START + rom_base`.
- `LifeSupportManager::poll(&mut bus, personality)`:
  - Handles `ResetRequest::BootReset` and `ResetRequest::DevicePROMReset` by incrementing `device_prom_reset_request_count` at offset in `EmbCommArea`.
  - Manages `fep_status`, `fep_busy`, and `fep_error` flags in `fepstat` word.

### `crates/xl1200-emu/src/life_support/cold_load.rs` ↔ Guest Ivory CPU
- `ColdLoadChannel::process_display_word(word)`:
  - Opcode `<31:24>`: 0 = `clsoDrawChar`, 1 = `clsoSetCursorpos`, 2 = `clsoClearRestOfLine`, 3 = `clsoClearRestOfWindow`, 5 = `clsoLozengedChar`, 10 = `clsoBeep`.
- `ColdLoadChannel::send_char(ch)`:
  - Transmits `(clsoInputChar << 24) | (modifiers << 12) | translated_char` into `keyboard_input_queue`.

## Code Layout
- `crates/xl1200-emu/src/life_support/mod.rs`: Manager, dynamic PROM sizing, reset handling.
- `crates/xl1200-emu/src/life_support/comm_area.rs`: Comm area slots, `device_prom_reset_request_count`.
- `crates/xl1200-emu/src/life_support/cold_load.rs`: Cold Load queues, drawing opcodes, character translations.
- `crates/xl1200-emu/src/terminal.rs`: Raw terminal guard, non-blocking stdin reader thread.
- `crates/xl1200-emu/src/main.rs`: CLI arguments, default paths for `--ux1200`, interactive streaming mode.
- `crates/xl1200-emu/tests/ux1200_diagnostic_tests.rs`: Milestone 2 diagnostic probing tests.
- `crates/xl1200-emu/tests/ux1200_autoboot_tests.rs`: Milestone 3 autoboot & command execution tests.
- `crates/xl1200-emu/tests/ux1200_terminal_streaming_tests.rs`: Milestone 4 interactive terminal streaming & E2E acceptance suite.
- `crates/xl1200-emu/tests/e2e_fep_tests.rs`: Multi-tier FEP lifecycle & regression tests.
