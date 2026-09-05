# Task Assignment: Milestone 3 Worker — Implement Dual Physical Console & Serial UART Subsystems

## Identity
- Role: Implementation Worker
- Working Directory: `/home/pl/projects/ivory/.agents/worker_m3/`
- Target Report: `/home/pl/projects/ivory/.agents/worker_m3/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/worker_m3/handoff.md`

## Objectives
Implement the dual physical console and serial UART hardware subsystems in `crates/xl1200-emu`:

1. **Physical B/W Framebuffer (`crates/xl1200-emu/src/hw/framebuffer.rs`)**:
   - Reference: `.agents/explorer_m3_1/report.md` and `.agents/explorer_m3_1/handoff.md`.
   - Physical address range: `0x0088_0000` to `0x008A_7FFF` (PMA), 40,960 32-bit words (163,840 bytes, 160 pages).
   - Dimensions: 1280 (width) × 1024 (height) 1-bit monochrome, stride 40 words (160 bytes) per scanline.
   - Pixel bit order: Bit 7 leftmost ($x=0$), Bit 0 rightmost ($x=7$) within each byte; big-endian byte sequence matching `memory[0] = 0xAA` on word `0xAAAAAAAA`.
   - Polarity: `DisplayPolarity::BlackOnWhite` (0=White, 1=Black) and `WhiteOnBlack`.
   - Dual dirty tracking: 160-bit page dirty bitmask (`PageDirtyMask`) and `dirty_lines: [bool; 1024]`.
   - Methods: `new()`, `read_word(addr)`, `write_word(addr, word)`, `set_pixel(x, y, on)`, `get_pixel(x, y)`, `clear_dirty()`, `dump_pbm()`.

2. **Console SLB Packet Queue (`crates/xl1200-emu/src/hw/console_slb.rs`)**:
   - Reference: `.agents/explorer_m3_2/report.md` and `.agents/explorer_m3_2/handoff.md`.
   - Physical address: `SLB_PORT_ADDR = 0x00880020`.
   - 16-bit packet queue: `%TYPE-KEY-DOWN` (`0x4000 | code`), `%TYPE-KEY-UP` (`0x5000 | code`), `%TYPE-MOUSE-MOVE` (`0x1000` canonical, with `0x2000` compatibility alias), `%TYPE-MOUSE-SWITCH` (`0x0000` canonical, with `0x3000` compatibility alias).
   - 88-key Symbolics scan code matrix (`#o000`–`#o127`).
   - Hawley 3-button mouse tracker with `#o73516240` bit reversal rotation.
   - Ring buffer with capacity, `push_packet`, `pop_packet`, `is_empty`, and non-blocking word read.

3. **Z8530 SCC UART Controller (`crates/xl1200-emu/src/hw/uart_z8530.rs`)**:
   - Reference: `.agents/explorer_m3_3/report.md`, `.agents/explorer_m3_3/proposed_uart_z8530.rs`.
   - Physical address base: `0x00880200` (Channel A CTL `0x00880200`, DAT `0x00880201`, Channel B CTL `0x00880202`, DAT `0x00880203`).
   - Registers: WR0–WR15, RR0–RR15. Baud rate generator with TC=14 for 9600 8N1 at 4.9152 MHz clock mode $\times 16$.
   - `SerialBackend` trait with `MemorySerialBackend`, `StdioSerialBackend`, `NullSerialBackend`.

4. **Domino 8032 Microcontroller & NXP1000 Serial Console (`crates/xl1200-emu/src/hw/domino_8032.rs`)**:
   - Reference: `.agents/explorer_m3_3/report.md`, `.agents/explorer_m3_3/proposed_domino_8032.rs`.
   - 2-position Debug Switch (`Normal` vs `Debug`).
   - ASCII `Control-_` (`0x1F`) Symbolics escape sequence decoding table.
   - Sticky modifier tracking (`Ctrl`, `Meta`, `Shift`).
   - 8032 calendar clock and Domino reset register.

5. **Interconnect & Export (`crates/xl1200-emu/src/hw/mod.rs`, `lib.rs`, `bus.rs`)**:
   - Wire all new components into `HardwareManager` using `RefCell` interior mutability.
   - In `is_hardware_address`, `read_word`, and `write_word`, match discrete peripheral registers (WD33C93, ESDI, IBUS, SLB, UART) FIRST, then check the framebuffer range `0x00880000..=0x008A7FFF`.
   - Export modules in `crates/xl1200-emu/src/lib.rs`.

6. **Integration Tests (`crates/xl1200-emu/tests/m3_console_integration_tests.rs`)**:
   - Create comprehensive tests covering framebuffer reads/writes, dirty page tracking, SLB key and mouse packet flow, Z8530 baud generation and character TX/RX, Domino Debug Switch and `Ctrl-_` escape translation, and bus interconnect routing.

## Mandatory Anti-Cheating & Integrity Invariant
DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

## Verification
- `nix develop --command cargo build --workspace`
- `nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests`
- `nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests`
- `nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests`
- `nix develop --command cargo test -p xl1200-emu --test standalone_tier3_combinations_tests`
- `nix develop --command cargo test -p xl1200-emu --test standalone_tier4_scenarios_tests`
- `nix develop --command cargo test --workspace`

## 2026-09-05T20:54:37Z
You are the Milestone 3 Worker for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/worker_m3/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and the three M3 explorer reports:
- `/home/pl/projects/ivory/.agents/explorer_m3_1/report.md` (framebuffer geometry, dirty tracking, P4 export)
- `/home/pl/projects/ivory/.agents/explorer_m3_2/report.md` (SLB packet queue, 88-key Symbolics scan code matrix, Hawley mouse)
- `/home/pl/projects/ivory/.agents/explorer_m3_3/report.md` (Z8530 SCC UART, Domino 8032, NXP1000 headless console, proposed code files: `/home/pl/projects/ivory/.agents/explorer_m3_3/proposed_uart_z8530.rs`, `/home/pl/projects/ivory/.agents/explorer_m3_3/proposed_domino_8032.rs`, `/home/pl/projects/ivory/.agents/explorer_m3_3/proposed_hw_integration.patch`)

MANDATORY INTEGRITY WARNING: DO NOT CHEAT. All implementations must be genuine. DO NOT hardcode test results, create dummy/facade implementations, or circumvent the intended task. A teamwork_preview_auditor will independently verify your work. Integrity violations WILL be detected and your work WILL be rejected.

Implement:
1. `crates/xl1200-emu/src/hw/framebuffer.rs`
2. `crates/xl1200-emu/src/hw/console_slb.rs`
3. `crates/xl1200-emu/src/hw/uart_z8530.rs`
4. `crates/xl1200-emu/src/hw/domino_8032.rs`
5. Update `crates/xl1200-emu/src/hw/mod.rs`, `crates/xl1200-emu/src/lib.rs`, and `bus.rs`
6. Create `crates/xl1200-emu/tests/m3_console_integration_tests.rs`

Verify with:
- nix develop --command cargo build --workspace
- nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests
- nix develop --command cargo test -p xl1200-emu --test standalone_tier1_tests
- nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests
- nix develop --command cargo test -p xl1200-emu --test standalone_tier3_combinations_tests
- nix develop --command cargo test -p xl1200-emu --test standalone_tier4_scenarios_tests
- nix develop --command cargo test --workspace

Write your report to `/home/pl/projects/ivory/.agents/worker_m3/report.md` and handoff report to `/home/pl/projects/ivory/.agents/worker_m3/handoff.md` and update `progress.md`.
When done, message your parent with your summary.
