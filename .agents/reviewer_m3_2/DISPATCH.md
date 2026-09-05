# Task Assignment: Milestone 3 Reviewer 2 — Z8530 UART, Domino 8032 & Interconnect Conformance

## Identity
- Role: Code & Architecture Reviewer
- Working Directory: `/home/pl/projects/ivory/.agents/reviewer_m3_2/`
- Target Report: `/home/pl/projects/ivory/.agents/reviewer_m3_2/report.md`
- Handoff Report: `/home/pl/projects/ivory/.agents/reviewer_m3_2/handoff.md`

## Objectives
Review `crates/xl1200-emu/src/hw/uart_z8530.rs`, `domino_8032.rs`, `hw/mod.rs`, and `bus.rs`:
1. Z8530 SCC UART:
   - Base address `0x00880200` (Channel A and Channel B control and data ports).
   - Registers WR0–WR15, RR0–RR15.
   - Baud rate generator with TC=14 for 9600 8N1 at 4.9152 MHz clock mode $\times 16$.
   - `SerialBackend` trait abstraction.
2. Domino 8032 & Headless Operation:
   - 2-position Debug Switch toggle (`Normal` vs `Debug`).
   - ASCII `Control-_` (`0x1F`) Symbolics escape sequence decoding table.
   - Sticky modifiers (`Control`, `Meta`, `Shift`).
   - Calendar clock and Domino reset register.
3. HardwareManager Interconnect:
   - Discrete register priority over framebuffer memory in `0x00880000` base.
   - Zone 31 VMA to PMA normalization (`0xF888_xxxx` $\leftrightarrow$ `0x0088_xxxx`).
4. Run verification tests:
   - `nix develop --command cargo build --workspace`
   - `nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests`
   - `nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests`
5. State explicit verdict: `APPROVE` or `REQUEST_CHANGES` with concrete rationale in `handoff.md`.

## 2026-09-05T21:01:46Z
You are Milestone 3 Reviewer 2 for the Symbolics Ivory XL1200 project.

Your task assignment and instructions are in:
`/home/pl/projects/ivory/.agents/reviewer_m3_2/DISPATCH.md`

Read `/home/pl/projects/ivory/.agents/ORIGINAL_REQUEST.md` (mandatory!), `/home/pl/projects/ivory/PROJECT.md`, and `/home/pl/projects/ivory/.agents/worker_m3/handoff.md`.
Review `crates/xl1200-emu/src/hw/uart_z8530.rs`, `domino_8032.rs`, `hw/mod.rs`, and `bus.rs`:
1. Z8530 SCC UART: base 0x00880200, WR0–WR15, RR0–RR15, baud rate generator TC=14 for 9600 8N1 at 4.9152 MHz, SerialBackend trait.
2. Domino 8032: 2-position Debug Switch (Normal vs Debug), ASCII Control-_ (0x1F) Symbolics escape sequence decoding table, sticky modifiers (Ctrl, Meta, Shift), calendar clock, reset register.
3. HardwareManager: discrete register priority over framebuffer memory in 0x00880000 base, Zone 31 VMA to PMA normalization.
4. Verify with:
   - nix develop --command cargo build --workspace
   - nix develop --command cargo test -p xl1200-emu --test m3_console_integration_tests
   - nix develop --command cargo test -p xl1200-emu --test standalone_tier2_boundaries_tests
Write your report to `/home/pl/projects/ivory/.agents/reviewer_m3_2/report.md` and handoff to `/home/pl/projects/ivory/.agents/reviewer_m3_2/handoff.md` with explicit verdict: APPROVE or REQUEST_CHANGES.
When done, message your parent with your summary.
