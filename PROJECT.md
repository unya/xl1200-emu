# Project: Ivory Emulator — Debugger on Halt, UX1200 Early Halt Resolution, and World Loading

## Architecture
- Interactive Debugger & Diagnostic Subsystem:
  - `--debugger-on-halt` CLI flag in `xl1200-emu` (defaults to active in interactive terminal mode, inactive in batch mode).
  - Interception of all CPU exceptions: sequencer errors, `%halt`, unsupported macroinstructions, non-callable indirect calls, bus faults, and uninitialized `DataType::Null` fetches.
  - Safe terminal mode transition: teardown of `RawTerminalGuard` and `NonBlockingStdinReader` before launching Rustyline REPL.
  - Non-interactive / batch safety: detection of non-TTY stdin (`!std::io::stdin().is_terminal()`) to emit diagnostic summary and post-mortem state capture without hanging.
  - REPL command enhancements: addition of `"u"` alias for disassembly.
- Firmware & Reset Vector Addressing:
  - Authentic Boot ROM virtual pointer translation: `0x00f8` prefix addresses are word offsets relative to `BOOT_ROM_START` (`0o777400000`).
  - Elimination of erroneous `+ bus.rom.word_count()` double-offset in `cpu.rs:117-124`, preventing entry into static type descriptor tables (`SmallRatio` .. `Null`).
- Storage Subsystem & Genera World Loading:
  - `DiskChannel` (Channel Type 1) with 1280-byte Ivory page size (`256 words * 5 bytes`).
  - Apple Partition Map (APM) partition offset support (`0x87d4bb00`) for `macivory/MacIvory_Virginal_9GB.img`.
  - Multi-DAP scatter-gather buffer transfer support in `EmbDiskQueueElement`.
  - Signal assertion: setting `DiskSignal` (bit 4) in `host_to_guest_signals` upon disk command completion.
  - Autoboot flow: FEP prompt -> `Hello I328` (loads `I328-LOADERS.FLOD` from DPN 860) -> `Load World FEP0:>Genera-8-3-Y2K-fixed.ilod.1` (DPN 1,045,324) -> `Start`.

## Feature Inventory
| # | Feature | Description | Milestone | Source |
|---|---------|-------------|-----------|--------|
| 1 | Debugger On Halt CLI Option | Add `--debugger-on-halt` flag to `main.rs`, enabled by default in interactive terminal streaming | M1 | ORIGINAL_REQUEST R1 |
| 2 | Unified CPU Halt Interception | Intercept `%halt`, sequencer errors, bus faults, non-callable calls, and traps in stepping loop | M1 | explorer_v6_debugger |
| 3 | Diagnostic Summary Formatter | Rich post-mortem output (PC, instruction, disassembly, registers SP/FP/LP/TOS/Cont/Ctrl, stack) | M1 | ORIGINAL_REQUEST R1 |
| 4 | Terminal Guard Safe Teardown | Safely exit raw termios and stop background stdin reader before launching REPL | M1 | explorer_v6_debugger |
| 5 | Non-Interactive Batch Safety | Prevent stdin deadlocks in automated test runs via `stdin().is_terminal()` discrimination | M1 | ORIGINAL_REQUEST R1 |
| 6 | Debugger Disassembly Alias `u` | Add `"u"` alias to `"disasm" | "d"` in `debugger.rs` | M1 | ORIGINAL_REQUEST R1 |
| 7 | Fix `CallIndirect` Halt Flag | Set `self.state.halted = true;` when indirect call target is non-callable | M1 | explorer_v6_debugger |
| 8 | Fix Reset Vector Base Offset | Remove erroneous `+ bus.rom.word_count()` double-offset addition in `cpu.rs:117-124` | M2 | ORIGINAL_REQUEST R2 |
| 9 | Authentic Boot ROM Routine Addressing | Align `0x00f8` prefix addresses to `BOOT_ROM_START` offset relative mapping | M2 | explorer_v6_ux_halt |
| 10 | Authentic UX1200 Boot Stepping Past Cycle 20 | Step past cycle 20 through FEP initialization without executing data descriptor tables | M2 | ORIGINAL_REQUEST R2 |
| 11 | Fix Disk Logical Page Size (1280 Bytes) | Change `WORDS_PER_PAGE * 4` (1024) to 1280 bytes per page in `disk.rs` | M3 | explorer_v6_world_load |
| 12 | APM Partition Base Offset Support | Support `0x87d4bb00` partition offset for `MacIvory FEP0` in `macivory/MacIvory_Virginal_9GB.img` | M3 | ORIGINAL_REQUEST R3 |
| 13 | Multi-DAP Scatter-Gather Transfers | Iterate through all buffer address pointers in `EmbDiskQueueElement` | M3 | explorer_v6_world_load |
| 14 | Disk Signal Assertion | Assert `DiskSignal` in `host_to_guest_signals` upon disk transaction completion | M3 | explorer_v6_world_load |
| 15 | Autoboot Genera World Loading | Script/drive FEP command loop to read `I328-LOADERS.FLOD` and load Genera world image | M3 | ORIGINAL_REQUEST R3 |
| 16 | Full Workspace Regression & 1GB Limit | Verify full test suite under `./scripts/test_1gb.sh` within 1GB memory limit | M4 | ORIGINAL_REQUEST R4 |
| 17 | Anti-Cheating Forensic Verification | Verify zero synthetic guest instructions, no mock bootloaders, real binary execution | M4 | ORIGINAL_REQUEST R4 |

## Milestones
| # | Name | Scope | Dependencies | Status |
|---|------|-------|-------------|--------|
| M1 | Debugger on Halt Facility | `--debugger-on-halt`, diagnostic summary, REPL terminal teardown, batch safety, `"u"` alias | none | IN_PROGRESS |
| M2 | UX1200 Early Halt Resolution | Fix reset vector calculation in `cpu.rs`, authentic Boot ROM offset, step past cycle 20 | M1 | PLANNED |
| M3 | Disk Subsystem & World Loading | 1280B page size, APM offset, multi-DAP, DiskSignal, autoboot Genera world | M2 | PLANNED |
| M4 | E2E Acceptance & Anti-Cheating Audit | `./scripts/test_1gb.sh`, forensic integrity audit, zero regressions | M3 | PLANNED |

## Interface Contracts
### `crates/xl1200-emu/src/debugger.rs` ↔ `main.rs`
- `Debugger::format_diagnostic_summary(&self, reason: &str) -> String`:
  Formats fault reason, cycle count, PC, PMA, memory word, disassembly, registers (SP, FP, LP, TOS, Continuation, Control), surrounding disassembly context, and top 8 control stack elements.
- `Debugger::print_diagnostic_summary(&self, reason: &str)`:
  Emits formatted diagnostic summary to stdout.

### `crates/xl1200-emu/src/life_support/disk.rs` ↔ Guest Ivory CPU
- Page size contract: `FEP_PAGE_SIZE = 1280` bytes.
- Offset formula: `byte_offset = partition_base + (cmd.page as u64 * FEP_PAGE_SIZE as u64)`.
- Signal contract: assert `CommAreaSlot::HostToGuestSignals` bit `DiskSignal (0x10)`.

## Code Layout
- `crates/xl1200-emu/src/debugger.rs`: Diagnostic summary formatter, REPL command handling, disassembly alias `"u"`.
- `crates/xl1200-emu/src/main.rs`: `--debugger-on-halt` CLI argument, execution loop halt interception, terminal guard teardown, non-interactive TTY discrimination.
- `crates/xl1200-emu/src/cpu.rs`: Reset vector calculation, non-callable indirect call halt flag.
- `crates/xl1200-emu/src/life_support/disk.rs`: 1280-byte page size, APM partition base offset, multi-DAP iteration, `DiskSignal` handshake.
- `crates/xl1200-emu/tests/`: Diagnostic tests, UX1200 boot tests, disk and autoboot tests.
