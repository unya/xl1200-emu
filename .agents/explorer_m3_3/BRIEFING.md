# BRIEFING — 2026-09-05T20:50:00Z

## Mission
Investigate and design Z8530 SCC UART and Domino 8032 / NXP1000 headless serial console for Milestone 3 of Symbolics Ivory XL1200 emulation.

## 🔒 My Identity
- Archetype: explorer
- Roles: Technical Explorer, Architecture Analyst
- Working directory: /home/pl/projects/ivory/.agents/explorer_m3_3
- Original parent: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Milestone: Milestone 3 (Dual Physical Console & Serial UART Emulation)

## 🔒 Key Constraints
- Read-only investigation — do NOT implement
- Base address 0x00880200 for Z8530 SCC
- Full support for WR0-WR15, RR0-RR15, baud rate generator TC=14 (9600 8N1 at 4.9152 MHz)
- Domino 8032 microcontroller & NXP1000 headless console: 2-position Debug Switch toggle, ASCII Ctrl-_ Symbolics escape sequence translator
- Host stream/stdio backend abstraction
- Zero synthetic guest code (anti-cheating rule)

## Current Parent
- Conversation ID: 3c3d6a80-4886-4806-bb23-152a44c9b00e
- Updated: not yet

## Investigation State
- **Explored paths**: `PROJECT.md`, `ORIGINAL_REQUEST.md`, `survey_console_explorer/report.md`, `survey_rom_explorer/report.md`, `crates/xl1200-emu/tests/standalone_harness/mod.rs`, `standalone_tier1_tests.rs`, `standalone_tier2_boundaries_tests.rs`, `standalone_tier3_combinations_tests.rs`, `standalone_tier4_scenarios_tests.rs`, `og2/combined-release/sys.sct/`
- **Key findings**: Z8530 register architecture, baud rate formula with TC=14 for 9600 8N1 at 4.9152MHz, base PMA 0x00880200, Channel A & B control and data register routing, NXP1000 Debug Switch semantics, Ctrl-_ escape table and sticky modifier tracking.
- **Unexplored areas**: None. Production files and integration patches authored, verified with standalone rustc, and documented.

## Key Decisions Made
- Architecture split: `uart_z8530.rs` for Zilog SCC peripheral emulation and host backend traits; `domino_8032.rs` for NXP1000 supervisory microcontroller, Debug Switch, and ASCII escape translation.
- Comprehensive host backend abstraction supporting in-memory buffers, stdio, and streams for testing and interactive CLI use.
- Verified standalone compilation of proposed modules with rustc.

## Artifact Index
- `.agents/explorer_m3_3/report.md` — Detailed technical analysis report
- `.agents/explorer_m3_3/handoff.md` — 5-component handoff report
- `.agents/explorer_m3_3/proposed_uart_z8530.rs` — Proposed production Rust code for Z8530
- `.agents/explorer_m3_3/proposed_domino_8032.rs` — Proposed production Rust code for Domino 8032
- `.agents/explorer_m3_3/proposed_hw_integration.patch` — Unified diff for HardwareManager bus routing
