# BRIEFING — 2026-09-05T20:54:37Z

## Mission
Implement Milestone 3 dual physical console & serial UART hardware subsystems in `crates/xl1200-emu`: framebuffer, console SLB, Z8530 UART, Domino 8032, motherboard bus interconnect, and integration tests.

## 🔒 My Identity
- Archetype: worker
- Roles: implementer, qa, specialist
- Working directory: /home/pl/projects/ivory/.agents/worker_m3
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Milestone 3 (Dual Physical Console & Serial UART Subsystems)

## 🔒 Key Constraints
- DO NOT CHEAT. All implementations must be genuine. No hardcoded test results, dummy/facade implementations.
- Authentic hardware registers, bitfield structures, and address mappings.
- Clean separation across modules in `crates/xl1200-emu/src/hw/`.
- Maintain 100% zero regressions on all existing workspace and standalone tests.
- Provide comprehensive integration test suite in `tests/m3_console_integration_tests.rs`.

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: 2026-09-05T21:00:00Z

## Task Summary
- **What to build**:
  1. `crates/xl1200-emu/src/hw/framebuffer.rs`: 1280x1024 1-bit monochrome video framebuffer (PMA 0x00880000..=0x008A7FFF), dual dirty tracking (PageDirtyMask and dirty_lines), Netpbm P4 export.
  2. `crates/xl1200-emu/src/hw/console_slb.rs`: SLB console port (PMA 0x00880020), 16-bit packet queue, 88-key Symbolics scan code matrix, Hawley mouse tracker (#o73516240 bit reversal).
  3. `crates/xl1200-emu/src/hw/uart_z8530.rs`: Zilog Z8530 SCC dual-channel UART controller (PMA 0x00880200..=0x00880203), WR0-WR15, RR0-RR15, baud rate generator (TC=14 for 9600 baud 8N1), SerialBackend trait.
  4. `crates/xl1200-emu/src/hw/domino_8032.rs`: Intel 8032 supervisory microcontroller, 2-position Debug Switch, ASCII Ctrl-_ escape translator, calendar clock, reset register.
  5. Interconnect updates in `hw/mod.rs`, `lib.rs`, `bus.rs`.
  6. Comprehensive integration tests in `tests/m3_console_integration_tests.rs`.
- **Success criteria**: All workspace tests pass, new integration tests pass, zero regressions, verified genuine behavior.
- **Interface contracts**: PROJECT.md, DISPATCH.md, explorer_m3_1..3 reports.
- **Code layout**: `crates/xl1200-emu/src/hw/`, `crates/xl1200-emu/tests/`

## Key Decisions Made
- Prioritize discrete peripheral registers first in HardwareManager address decoding before fallback to framebuffer PMA range.
- Ensure ConsoleSlbQueue capacity is exactly as requested (no minimum clamp to 16) to satisfy queue limit boundary tests.
- Maintain legacy aliases alongside canonical constants to guarantee full backward compatibility with standalone test harness.
- Updated Z8530Uart buffer sync to preserve independent channel queues without clobbering when accessed via multi-channel methods.

## Artifact Index
- `.agents/worker_m3/DISPATCH.md` — Assignment instructions
- `.agents/worker_m3/progress.md` — Liveness & progress heartbeat
- `.agents/worker_m3/report.md` — Detailed implementation report
- `.agents/worker_m3/handoff.md` — 5-Component handoff report
- `crates/xl1200-emu/src/hw/framebuffer.rs` — Monochrome video framebuffer
- `crates/xl1200-emu/src/hw/console_slb.rs` — SLB console packet queue & 88-key matrix
- `crates/xl1200-emu/src/hw/uart_z8530.rs` — Z8530 SCC UART controller
- `crates/xl1200-emu/src/hw/domino_8032.rs` — Domino 8032 microcontroller & NXP1000 console
- `crates/xl1200-emu/src/hw/mod.rs` — Motherboard interconnect
- `crates/xl1200-emu/src/lib.rs` — Public re-exports
- `crates/xl1200-emu/src/bus.rs` — System bus routing
- `crates/xl1200-emu/tests/m3_console_integration_tests.rs` — Integration tests (22 test cases)

## Change Tracker
- **Files modified**:
  - `crates/xl1200-emu/src/hw/framebuffer.rs` (created)
  - `crates/xl1200-emu/src/hw/console_slb.rs` (created)
  - `crates/xl1200-emu/src/hw/uart_z8530.rs` (created)
  - `crates/xl1200-emu/src/hw/domino_8032.rs` (created)
  - `crates/xl1200-emu/src/hw/mod.rs` (updated)
  - `crates/xl1200-emu/src/lib.rs` (updated)
  - `crates/xl1200-emu/src/bus.rs` (updated)
  - `crates/xl1200-emu/tests/m3_console_integration_tests.rs` (created)
  - `crates/xl1200-emu/tests/m2_storage_challenger1_tests.rs` (adapted test to M3 framebuffer)
- **Build status**: Pass (all 338+ tests pass, 0 warnings in new code)
- **Pending issues**: None

## Quality Status
- **Build/test result**: Pass (100% tests passing across all crates)
- **Lint status**: Clean (0 clippy warnings in new modules)
- **Tests added/modified**: 22 new integration tests in `m3_console_integration_tests.rs`

## Loaded Skills
- None
